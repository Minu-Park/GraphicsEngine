// Keep runtime contract assertions active in optimized test builds.
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <GraphicsEngine/GraphicsFrame.h>

#include <cassert>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <list>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();

template <typename T>
GraphicsChannel wordChannel(const GraphicsChannelRole role, const int columns, const std::uint32_t part = 0U)
{
    constexpr auto kBits = static_cast<std::uint8_t>(sizeof(T) * 8U);
    const std::uint16_t one = 1U;
    const bool little = *reinterpret_cast<const std::uint8_t*>(&one) == 1U;
    GraphicsChannel channel;
    channel.role = role;
    channel.type = std::is_floating_point_v<T> ? GraphicsSampleType::Float
        : std::is_signed_v<T>                  ? GraphicsSampleType::Signed
                                               : GraphicsSampleType::Unsigned;
    channel.bits = kBits;
    GraphicsSamplePosition position;
    position.part = part;
    position.groupStepBits = kBits;
    position.bitRanges = {{0U, kBits}};
    position.rowStepBits = std::int64_t{columns} * kBits;
    position.wordBits = kBits;
    position.byteOrder = little ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
    channel.position = position;
    return channel;
}

/** The layout of a format that only the vendor knows. */
GraphicsSampleComponentLayout vendorLayout(const int width, const int height)
{
    GraphicsSampleComponentLayout layout;
    layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Vendor, 7U, std::nullopt, "Example vendor"};
    layout.extent = GraphicsSampleExtent{static_cast<std::uint64_t>(width), static_cast<std::uint64_t>(height)};
    layout.parts.emplace_back();
    return layout;
}

/** Builds a frame and keeps the source bytes, which the builder reads until it publishes. */
struct Producer
{
    GraphicsFrameBuilder builder;
    std::list<std::vector<std::uint8_t>> kept;

    void add(const char* const id, const GraphicsSampleComponentLayout& layout, std::vector<std::uint8_t> bytes)
    {
        kept.push_back(std::move(bytes));
        (void)builder.addSourceComponent(id, layout, {{kept.back().data(), kept.back().size()}});
    }

    template <typename T>
    void add(const char* const id, const GraphicsSampleComponentLayout& layout, const std::vector<T>& samples)
    {
        const auto* const first = reinterpret_cast<const std::uint8_t*>(samples.data());
        add(id, layout, std::vector<std::uint8_t>(first, first + samples.size() * sizeof(T)));
    }

    template <typename T>
    void add(const char* const id, const int width, const int height, const std::vector<T>& samples,
             const GraphicsChannelRole role = GraphicsChannelRole::CoordinateC)
    {
        auto layout = vendorLayout(width, height);
        layout.channels.push_back(wordChannel<T>(role, width));
        add(id, layout, samples);
    }

    GraphicsFrame publish()
    {
        auto result = builder.publish();
        assert(result);
        return std::move(result).value();
    }
};

bool same(const double left, const double right) { return left == right || (std::isnan(left) && std::isnan(right)); }

/** Compares every way to read the calibrated values of a field; NaN means an invalid sample. */
void checkPhysical(const GraphicsFieldReader& reader, const std::vector<double>& expected)
{
    assert(reader && reader.problem() == nullptr);
    assert(expected.size() == static_cast<std::size_t>(reader.width()) * static_cast<std::size_t>(reader.height()));
    int calls = 0;
    const auto check = [&](const auto& values) {
        ++calls;
        for (int y = 0; y < reader.height(); ++y)
            for (int x = 0; x < reader.width(); ++x)
            {
                const double wanted = expected[static_cast<std::size_t>(y * reader.width() + x)];
                assert(same(values(x, y), wanted));
                assert(same(reader.physical(x, y).value_or(kNaN), wanted));
            }
    };
    reader.visit(check);
    reader.visitAs<float, std::uint16_t>(check);
    assert(calls == 2);
    assert(!reader.physical(-1, 0) && !reader.physical(0, -1));
    assert(!reader.physical(reader.width(), 0) && !reader.physical(0, reader.height()));
}

void checkUnreadable(const GraphicsFieldReader& reader, const std::string_view reason)
{
    assert(!reader && reader.problem() != nullptr && reason == reader.problem());
    assert(reader.width() == 0 && reader.height() == 0 && !reader.value(0, 0) && !reader.physical(0, 0));
    reader.visit([](const auto&) { assert(false); });
    reader.visitAs<float>([](const auto&) { assert(false); });
}

void calibrationIsAppliedWhenReading()
{
    Producer producer;
    producer.add<std::int16_t>("range", 3, 2, {-32768, -1, 0, 1, 2, 32767});
    const GraphicsFrame frame = producer.publish();

    GraphicsField field;
    field.samples = {"range", 0U};
    checkPhysical(frame.read(field), {-32768.0, -1.0, 0.0, 1.0, 2.0, 32767.0});

    field.scale = 0.001;
    field.offset = 100.0;
    field.invalidValue = -32768.0;
    const auto reader = frame.read(field);
    checkPhysical(reader, {kNaN, -1.0 * 0.001 + 100.0, 100.0, 1.0 * 0.001 + 100.0, 2.0 * 0.001 + 100.0,
                           32767.0 * 0.001 + 100.0});
    // The stored value is the one of the producer, also for an invalid sample.
    assert(reader.value(0, 0) == -32768.0 && reader.value(2, 1) == 32767.0);
    assert(reader.samples().channel().type == GraphicsSampleType::Signed && reader.samples().channel().bits == 16U);
    assert(reader.samples().view<std::int16_t>().has_value());
}

void largeNumbersStayDistinct()
{
    Producer producer;
    producer.add<double>("float64", 2, 1, {16777216.0, 16777217.0});
    producer.add<std::int32_t>("int32", 2, 1, {16777216, 16777217});
    const GraphicsFrame frame = producer.publish();
    for (const char* const id : {"float64", "int32"})
    {
        GraphicsField field;
        field.samples = {id, 0U};
        checkPhysical(frame.read(field), {16777216.0, 16777217.0});
    }
}

void numbersKeepTheirValue()
{
    constexpr auto kLargest = (std::numeric_limits<std::uint64_t>::max)();
    constexpr auto kLeast = (std::numeric_limits<std::int64_t>::min)();
    constexpr double kTwoTo64 = 18446744073709551616.0;
    static_assert(GraphicsNumber(kLargest) != GraphicsNumber(kLargest - 1U) && GraphicsNumber(kLargest) != GraphicsNumber(kTwoTo64));
    static_assert(GraphicsNumber(kLeast) == GraphicsNumber(-9223372036854775808.0) && GraphicsNumber(kLeast).as<std::int64_t>() == kLeast);
    static_assert(GraphicsNumber(-1) != GraphicsNumber(kLargest) && GraphicsNumber(-1) == GraphicsNumber(-1.0F));
    static_assert(GraphicsNumber(-0.0) == GraphicsNumber(0) && GraphicsNumber() == GraphicsNumber(0U));
    static_assert(GraphicsNumber(9007199254740993) != GraphicsNumber(9007199254740992.0));
    static_assert(!GraphicsNumber(kLargest).as<double>() && !GraphicsNumber(kLargest).as<std::int64_t>()
                  && GraphicsNumber(kLargest).toDouble() == kTwoTo64);
    static_assert(!GraphicsNumber(-1).as<std::uint8_t>() && !GraphicsNumber(-129).as<std::int8_t>()
                  && GraphicsNumber(-128.0).as<std::int8_t>() == std::int8_t{-128} && !GraphicsNumber(256).as<std::uint8_t>());
    static_assert(GraphicsNumber(0.5).as<double>() == 0.5 && !GraphicsNumber(0.5).as<int>() && !GraphicsNumber(1.0e300).as<std::uint64_t>());
    assert(GraphicsNumber(kNaN) != GraphicsNumber(kNaN) && std::isnan(*GraphicsNumber(kNaN).as<double>()));
    assert(GraphicsNumber(std::numeric_limits<double>::infinity()).as<double>() == std::numeric_limits<double>::infinity());
}

/** The largest number is the usual mark for "no value", and its neighbor is a measurement. */
void invalidIntegersAreComparedExactly()
{
    constexpr auto kLargest = (std::numeric_limits<std::uint64_t>::max)();
    constexpr auto kLeast = (std::numeric_limits<std::int64_t>::min)();
    Producer producer;
    producer.add<std::uint64_t>("unsigned", 3, 1, {kLargest, kLargest - 1U, 5U});
    producer.add<std::int64_t>("signed", 3, 1, {kLeast, kLeast + 1, -5});
    producer.add<double>("real", 3, 1, {18446744073709551616.0, 1.0, 5.0});
    producer.add<std::uint8_t>("valid", 3, 1, {1U, 1U, 0U}, GraphicsChannelRole::Validity);
    const GraphicsFrame frame = producer.publish();
    GraphicsField field;
    field.samples = {"unsigned", 0U};
    checkPhysical(frame.read(field), {18446744073709551616.0, 18446744073709551616.0, 5.0});
    field.invalidValue = kLargest;
    checkPhysical(frame.read(field), {kNaN, 18446744073709551616.0, 5.0});
    assert(frame.read(field).value(0, 0) == 18446744073709551616.0);
    // The nearest double is no value of this channel.
    field.invalidValue = 18446744073709551616.0;
    checkPhysical(frame.read(field), {18446744073709551616.0, 18446744073709551616.0, 5.0});
    field.invalidValue = kLargest;
    field.validity = {"valid", 0U};
    checkPhysical(frame.read(field), {kNaN, 18446744073709551616.0, kNaN});
    field = {};
    field.samples = {"signed", 0U};
    field.scale = 2.0;
    field.invalidValue = kLeast;
    checkPhysical(frame.read(field), {kNaN, -18446744073709551616.0, -10.0});
    // An integer that double does not hold marks nothing among doubles.
    field = {};
    field.samples = {"real", 0U};
    field.invalidValue = kLargest;
    checkPhysical(frame.read(field), {18446744073709551616.0, 1.0, 5.0});
}

/** A scale and an offset apply to the stored integer, not to the double that is nearest to it. */
void calibrationReadsTheExactInteger()
{
    constexpr auto kLargest = (std::numeric_limits<std::uint64_t>::max)();
    constexpr auto kLeast = (std::numeric_limits<std::int64_t>::min)();
    constexpr double kTwoTo53 = 9007199254740992.0;
    Producer producer;
    producer.add<std::int64_t>("signed", 4, 1, {9007199254740993, -9007199254740993, kLeast, kLeast + 1});
    producer.add<std::uint64_t>("unsigned", 4, 1, {9007199254740993U, kLargest, kLargest - 1U, 0U});
    producer.add<std::uint8_t>("valid", 4, 1, {1U, 0U, 1U, 1U}, GraphicsChannelRole::Validity);
    producer.add<std::uint16_t>("words", 4, 1, {1U, 0U, 256U, 1U}, GraphicsChannelRole::Validity);
    const GraphicsFrame frame = producer.publish();

    GraphicsField field;
    field.samples = {"signed", 0U};
    field.offset = -kTwoTo53;
    checkPhysical(frame.read(field), {1.0, -2.0 * kTwoTo53, -9232379236109516800.0, -9232379236109516800.0});
    field.offset = 9223372036854775808.0;
    checkPhysical(frame.read(field), {9232379236109516801.0, 9214364837600034815.0, 0.0, 1.0});
    field.offset = kTwoTo53;
    field.invalidValue = kLeast;
    for (const char* const valid : {"valid", "words"})
    {
        field.validity = {valid, 0U};
        checkPhysical(frame.read(field), {2.0 * kTwoTo53, kNaN, kNaN, -9214364837600034816.0});
    }

    field = {};
    field.samples = {"unsigned", 0U};
    field.offset = -18446744073709551616.0;
    checkPhysical(frame.read(field), {-18437736874454810624.0, -1.0, -2.0, -18446744073709551616.0});
    // Half a unit of 2^53 + 1 is a double again.
    field.scale = 0.5;
    field.offset = -kTwoTo53 / 2.0;
    field.invalidValue = kLargest;
    checkPhysical(frame.read(field), {0.5, kNaN, 9218868437227405311.0, -kTwoTo53 / 2.0});
    // The product has a rounding error of its own, which is larger than this result.
    field.scale = 0.001;
    field.offset = -18446744073709551.0;
    field.invalidValue.reset();
    assert(std::abs(*frame.read(field).physical(1, 0) + 0.001) < 1.0e-12);
    // A result that is no finite number stays invalid.
    field.scale = 1.0e300;
    checkPhysical(frame.read(field), {kNaN, kNaN, kNaN, field.offset});
}

void valuesThatAreNotFiniteAreInvalid()
{
    Producer producer;
    producer.add<float>("z", 4, 1, {1.5F, std::numeric_limits<float>::quiet_NaN(),
                                           std::numeric_limits<float>::infinity(), -2.0F});
    producer.add<double>("wide", 2, 1, {1.0e300, 1.0});
    const GraphicsFrame frame = producer.publish();
    GraphicsField field;
    field.samples = {"z", 0U};
    const auto reader = frame.read(field);
    checkPhysical(reader, {1.5, kNaN, kNaN, -2.0});
    assert(reader.value(2, 0) == kInfinity);

    // A calibration that leaves the range of a double does not produce an infinite coordinate.
    field.samples = {"wide", 0U};
    field.scale = 1.0e300;
    checkPhysical(frame.read(field), {kNaN, 1.0e300});
}

void validityChannelDecides()
{
    Producer producer;
    producer.add<std::uint16_t>("z", 3, 2, {10, 20, 30, 40, 50, 60});
    producer.add<std::uint8_t>("bytes", 3, 2, {1, 0, 255, 0, 2, 1}, GraphicsChannelRole::Validity);
    producer.add<std::uint16_t>("words", 3, 2, {1, 0, 256, 0, 2, 1}, GraphicsChannelRole::Validity);

    // One bit for each sample: 1, 0, 1 and 0, 1, 1, each row in a byte of its own.
    auto packed = vendorLayout(3, 2);
    auto channel = wordChannel<std::uint8_t>(GraphicsChannelRole::Validity, 1);
    channel.bits = 1U;
    channel.position->bitRanges = {{0U, 1U}};
    channel.position->groupStepBits = 1U;
    packed.channels.push_back(channel);
    producer.add("bits", packed, std::vector<std::uint8_t>{0x05U, 0x06U});

    auto truncated = vendorLayout(3, 2);
    truncated.channels.push_back(wordChannel<std::uint8_t>(GraphicsChannelRole::Validity, 3));
    producer.add("truncated", truncated, std::vector<std::uint8_t>{1U, 1U, 1U, 1U});
    producer.add<std::uint8_t>("small", 2, 2, {1, 1, 1, 1}, GraphicsChannelRole::Validity);
    const GraphicsFrame frame = producer.publish();

    GraphicsField field;
    field.samples = {"z", 0U};
    field.scale = 2.0;
    field.invalidValue = 60.0;
    for (const char* const id : {"bytes", "words", "bits"})
    {
        field.validity = GraphicsChannelRef{id, 0U};
        checkPhysical(frame.read(field), {20.0, kNaN, 60.0, kNaN, 100.0, kNaN});
    }
    // Validity that was not received does not make a sample valid.
    field.validity = GraphicsChannelRef{"truncated", 0U};
    checkPhysical(frame.read(field), {20.0, 40.0, 60.0, 80.0, kNaN, kNaN});

    field.validity = GraphicsChannelRef{"small", 0U};
    checkUnreadable(frame.read(field), "the validity channel has another size than the samples");
    field.validity = GraphicsChannelRef{"missing", 0U};
    checkUnreadable(frame.read(field), "the frame has no such source component");
}

/** A mark that is not a number says nothing, so it does not make a sample valid. */
void marksThatAreNotFiniteAreNotValid()
{
    Producer producer;
    producer.add<std::uint16_t>("z", 3, 2, {10, 20, 30, 40, 50, 60});
    producer.add<float>("floats", 3, 2, {1.0F, static_cast<float>(kNaN), static_cast<float>(kInfinity),
                                         static_cast<float>(-kInfinity), 0.0F, -0.5F}, GraphicsChannelRole::Validity);
    producer.add<double>("doubles", 3, 2, {1.0, kNaN, kInfinity, -kInfinity, 0.0, -0.5}, GraphicsChannelRole::Validity);
    const GraphicsFrame frame = producer.publish();
    GraphicsField field;
    field.samples = {"z", 0U};
    for (const char* const id : {"floats", "doubles"})
    {
        field.validity = GraphicsChannelRef{id, 0U};
        checkPhysical(frame.read(field), {10.0, kNaN, kNaN, kNaN, kNaN, 60.0});
    }
}

void unreadableFieldsTellWhy()
{
    checkUnreadable(GraphicsFieldReader{}, "no field was opened");
    checkUnreadable(GraphicsFrame{}.read(GraphicsField{}), "the frame has no such source component");

    Producer producer;
    producer.add<std::uint16_t>("z", 1, 1, {1});
    auto unknown = vendorLayout(1, 1);
    GraphicsChannel channel;
    channel.role = GraphicsChannelRole::CoordinateC;
    unknown.channels.push_back(channel);
    producer.add("unknown", unknown, std::vector<std::uint8_t>{0U});
    const GraphicsFrame frame = producer.publish();

    GraphicsField field;
    field.samples = {"z", 1U};
    checkUnreadable(frame.read(field), "the component has no such channel");
    field.samples = {"unknown", 0U};
    checkUnreadable(frame.read(field), "the position of the samples is not described");
    assert(frame.sourceComponents()[1].payload.layout.channels[0].role == GraphicsChannelRole::CoordinateC);
    field.samples = {"z", 0U};
    for (const double value : {kNaN, kInfinity})
    {
        field.scale = value;
        checkUnreadable(frame.read(field), "the scale and the offset must be finite");
        field.scale = 1.0;
        field.offset = value;
        checkUnreadable(frame.read(field), "the scale and the offset must be finite");
        field.offset = 0.0;
    }
}

void channelsOfOneComponentAreIndependent()
{
    // X, Y and Z of three points, one after the other, with a scale for each axis.
    const std::vector<std::int32_t> xyz{1, 2, 3, 4, 5, 6, 7, 8, 9};
    auto layout = vendorLayout(3, 1);
    for (std::uint32_t axis = 0U; axis < 3U; ++axis)
    {
        auto channel = wordChannel<std::int32_t>(GraphicsChannelRole::CoordinateA, 9);
        channel.role = static_cast<GraphicsChannelRole>(static_cast<unsigned>(channel.role) + axis);
        channel.position->firstBit = axis * 32U;
        channel.position->groupStepBits = 96U;
        layout.channels.push_back(channel);
    }
    Producer producer;
    producer.add("points", layout, xyz);
    const GraphicsFrame frame = producer.publish();
    for (std::uint32_t axis = 0U; axis < 3U; ++axis)
    {
        GraphicsField field;
        field.samples = {"points", axis};
        field.scale = 0.5 * (axis + 1U);
        field.offset = axis;
        const auto expected = [&](const std::uint32_t point) {
            return (point * 3U + axis + 1U) * field.scale + field.offset;
        };
        checkPhysical(frame.read(field), {expected(0U), expected(1U), expected(2U)});
    }
}

void refusedDeclarations()
{
    using Layout = GraphicsSampleComponentLayout;
    const auto refuse = [](const std::string& reason, const std::function<void(Layout&)>& change) {
        auto layout = vendorLayout(2, 1);
        layout.channels.push_back(wordChannel<std::uint8_t>(GraphicsChannelRole::Mosaic, 2));
        const std::uint8_t bytes[2] = {1U, 2U};
        {
            GraphicsFrameBuilder builder;
            (void)builder.addSourceComponent("source", layout, {{bytes, 2U}});
            assert(builder.publish());
        }
        change(layout);
        GraphicsFrameBuilder builder;
        (void)builder.addSourceComponent("source", layout, {{bytes, 2U}});
        const auto result = builder.publish();
        assert(!result && result.error() == GraphicsFrameError::InvalidInput);
        assert(std::string(result.reason()).find(reason) != std::string::npos);
    };
    refuse("a channel refers to a part that does not exist", [](Layout& layout) { layout.channels[0].position->part = 1U; });
    refuse("compressed samples have no position",
           [](Layout& layout) { layout.parts[0].kind = GraphicsSampleStorageKind::Encoded; });
    refuse("the type of the samples is not described",
           [](Layout& layout) { layout.channels[0].type = GraphicsSampleType::Unknown; });
    refuse("samples of this size are not supported", [](Layout& layout) { layout.channels[0].bits = 0U; });
    refuse("the arrangement of the samples is not valid", [](Layout& layout) { layout.channels[0].columnsPerSample = 0U; });
    refuse("the bit ranges do not form a sample", [](Layout& layout) { layout.channels[0].bits = 7U; });
    refuse("the byte order is not described", [](Layout& layout) {
        layout.channels[0].position->wordBits = 16U;
        layout.channels[0].position->byteOrder = GraphicsSampleByteOrder::Unspecified;
    });
    // A forgotten order is not taken for the order of this computer.
    refuse("the byte order is not described", [](Layout& layout) {
        GraphicsSamplePosition position;
        position.groupStepBits = 16U;
        position.rowStepBits = 32;
        position.wordBits = 16U;
        layout.channels[0].bits = 16U;
        layout.channels[0].position = position;
    });
    refuse("the byte order of a channel contradicts its part", [](Layout& layout) {
        layout.channels[0].position->wordBits = 16U;
        layout.channels[0].position->byteOrder = GraphicsSampleByteOrder::LittleEndian;
        layout.parts[0].byteOrder = GraphicsSampleByteOrder::BigEndian;
    });
    refuse("the distance between the samples of a channel is zero",
           [](Layout& layout) { layout.channels[0].position->groupStepBits = 0U; });
    refuse("the distance between the rows of a channel is zero", [](Layout& layout) {
        layout.extent = GraphicsSampleExtent{2U, 2U};
        layout.channels[0].position->rowStepBits = 0;
    });
    refuse("the mosaic pattern does not have columns * rows colors", [](Layout& layout) {
        layout.mosaic = GraphicsMosaicPattern{2U, 2U, {GraphicsChannelRole::Red}};
    });
    refuse("a mosaic pattern needs a declared channel", [](Layout& layout) {
        layout.channels.clear();
        layout.mosaic = GraphicsMosaicPattern{1U, 1U, {GraphicsChannelRole::Red}};
    });
}

/** A later version can describe a format that a producer had to describe itself. Its frames must keep their meaning. */
void declaredChannelsCount()
{
    const GraphicsFormatIdentity mono8{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    for (const bool reported : {true, false})
    {
        auto layout = vendorLayout(2, 1);
        if (reported) layout.format = mono8;
        else layout.standardLayoutFormat = mono8;
        layout.channels.push_back(wordChannel<std::int8_t>(GraphicsChannelRole::CoordinateC, 2));
        layout.channels.push_back(wordChannel<std::uint8_t>(GraphicsChannelRole::Confidence, 2));
        layout.channels[1].position->firstBit = 16U;
        Producer producer;
        producer.add("source", layout, std::vector<std::uint8_t>{0xFFU, 0x80U, 7U, 9U});
        const GraphicsFrame frame = producer.publish();
        const auto channels = graphicsChannelLayout(frame.sourceComponents()[0].payload.layout);
        assert(channels.problem == nullptr && channels.channels.size() == 2U);
        assert(channels.channels[0].role == GraphicsChannelRole::CoordinateC);
        const auto height = frame.read(GraphicsChannelRef{"source", 0U});
        const auto confidence = frame.read(GraphicsChannelRef{"source", 1U});
        assert(height && height.value(0, 0) == -1.0 && height.value(1, 0) == -128.0);
        assert(confidence && confidence.value(0, 0) == 7.0 && confidence.value(1, 0) == 9.0);
    }
}

/** What a later version describes in a way that this one does not know is kept and is not read. */
void laterDescriptionsAreKept()
{
    using Layout = GraphicsSampleComponentLayout;
    const auto keep = [](const std::string_view reason, const bool standard, const std::function<void(Layout&)>& change) {
        auto layout = vendorLayout(2, 1);
        layout.parts[0].kind = GraphicsSampleStorageKind::Raster;
        layout.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 16U};
        if (standard) layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
        else layout.channels.push_back(wordChannel<std::uint8_t>(GraphicsChannelRole::CoordinateC, 2));
        change(layout);
        Producer producer;
        producer.add("later", layout, std::vector<std::uint8_t>{1U, 2U});
        producer.add<std::uint8_t>("known", 2, 1, {3U, 4U});
        const GraphicsFrame frame = producer.publish();
        const auto& kept = frame.sourceComponents()[0].payload;
        assert(kept.partBytes[0].size() == 2U && kept.partBytes[0][1] == 2U);
        assert(kept.layout.parts[0].kind == layout.parts[0].kind);
        assert(kept.layout.parts[0].raster->boundary == layout.parts[0].raster->boundary);
        const auto channels = graphicsChannelLayout(kept.layout);
        assert(channels.problem == reason && channels.channels.size() == 1U && !channels.channels[0].position);
        GraphicsField field;
        field.samples = {"later", 0U};
        checkUnreadable(frame.read(field), reason);
        assert(frame.read(field.samples).problem() == reason);
        assert(frame.read(GraphicsChannelRef{"known", 0U}).value(1, 0) == 4.0);
    };
    const auto kind = static_cast<GraphicsSampleStorageKind>(200);
    const auto boundary = static_cast<GraphicsSampleRowBoundary>(200);
    for (const bool standard : {false, true})
    {
        keep("this version does not know how the part is stored", standard,
             [=](Layout& layout) { layout.parts[0].kind = kind; });
        keep("this version does not know how the rows of the part follow each other", standard,
             [=](Layout& layout) { layout.parts[0].raster->boundary = boundary; });
        keep("this version does not know the byte order", standard,
             [](Layout& layout) { layout.parts[0].byteOrder = static_cast<GraphicsSampleByteOrder>(200); });
        keep("this version does not know the bit order", standard,
             [](Layout& layout) { layout.parts[0].bitOrder = static_cast<GraphicsSampleBitOrder>(200); });
    }
    keep("this version does not know the type of the samples", false,
         [](Layout& layout) { layout.channels[0].type = static_cast<GraphicsSampleType>(200); });
    keep("this version does not know the byte order", false,
         [](Layout& layout) { layout.channels[0].position->byteOrder = static_cast<GraphicsSampleByteOrder>(200); });
    keep("this version does not know the bit order", false,
         [](Layout& layout) { layout.channels[0].position->bitOrder = static_cast<GraphicsSampleBitOrder>(200); });
}

void declaredMosaicIsKept()
{
    auto layout = vendorLayout(2, 1);
    layout.channels.push_back(wordChannel<std::uint8_t>(GraphicsChannelRole::Mosaic, 2));
    layout.mosaic = GraphicsMosaicPattern{2U, 1U, {GraphicsChannelRole::White, GraphicsChannelRole::Blue}};
    Producer producer;
    producer.add("source", layout, std::vector<std::uint8_t>{1U, 2U});
    const GraphicsFrame frame = producer.publish();
    const auto channels = graphicsChannelLayout(frame.sourceComponents()[0].payload.layout);
    assert(channels.problem == nullptr && channels.width == 2U && channels.height == 1U && channels.mosaic);
    assert(channels.mosaic->at(0U, 5U) == GraphicsChannelRole::White);
    assert(channels.mosaic->at(3U, 0U) == GraphicsChannelRole::Blue);
}

/** An image is one channel, or the channels of one color. */
/** An edit keeps every stored value, so its copy never has fewer bits than the sensor delivered. */
void editsKeepTheBitsOfTheSensor()
{
    using Role = GraphicsChannelRole;
    // Colors of a 12-bit sensor in words of sixteen bits, and an opacity of eight.
    const std::array<std::uint16_t, 3> colors{100U, 200U, 4095U};
    const std::uint8_t opacity = 7U;
    GraphicsFrameBuilder builder;
    auto layout = vendorLayout(1, 1);
    layout.parts.resize(4U);
    for (const Role role : {Role::Red, Role::Green, Role::Blue})
        layout.channels.push_back(wordChannel<std::uint16_t>(role, 1, static_cast<std::uint32_t>(layout.channels.size())));
    layout.channels.push_back(wordChannel<std::uint8_t>(Role::Alpha, 1, 3U));
    const std::vector<GraphicsSamplePartSource> parts{{&colors[0], 2U}, {&colors[1], 2U}, {&colors[2], 2U}, {&opacity, 1U}};
    const auto source = builder.addSourceComponent("source", layout, parts.data(), parts.size());
    builder.addImage("image", source)->significantBits = 12U;
    const auto frame = builder.publish();
    assert(frame);
    const GraphicsImage& image = frame.value().images().front().payload;

    const auto bitsAfter = [&](const auto& edit) {
        GraphicsFrameBuilder edited(frame.value());
        edit(edited);
        const auto result = edited.publish();
        return result ? int(result.value().images().front().payload.significantBits) : -1;
    };
    assert(bitsAfter([&](GraphicsFrameBuilder& edited) { (void)edited.edit<std::uint8_t>(image.channels[3U]).data(); }) == 12);
    assert(bitsAfter([&](GraphicsFrameBuilder& edited) { (void)edited.edit<std::uint16_t>(image.channels[0U]).data(); }) == 12);
    assert(bitsAfter([&](GraphicsFrameBuilder& edited) { (void)edited.edit<float>(image).data(); }) == 12);
    // Refused: eight bits cannot hold every value of sixteen.
    assert(bitsAfter([&](GraphicsFrameBuilder& edited) { (void)edited.edit<std::uint8_t>(image.channels[0U]).data(); }) == -1);
}

void imagesHaveWholeColors()
{
    using Role = GraphicsChannelRole;
    const std::uint8_t bytes[4] = {1U, 2U, 3U, 4U};
    const auto reasonOf = [&](const std::vector<Role>& roles) {
        GraphicsFrameBuilder builder;
        auto layout = vendorLayout(1, 1);
        layout.parts.resize(roles.size());
        std::vector<GraphicsSamplePartSource> parts;
        for (std::size_t i = 0U; i < roles.size(); ++i)
        {
            layout.channels.push_back(wordChannel<std::uint8_t>(roles[i], 1, static_cast<std::uint32_t>(i)));
            parts.push_back({bytes + i, 1U});
        }
        const auto source = builder.addSourceComponent("source", layout, parts.data(), parts.size());
        (void)builder.addImage("image", source);
        const auto frame = builder.publish();
        return frame ? std::string() : std::string(frame.reason());
    };
    const char* const refused = "an image has one channel, or red, green and blue with or without alpha, "
                                "or luma and both chroma channels";
    for (const Role role : {Role::Unknown, Role::Mono, Role::CoordinateC, Role::Red}) assert(reasonOf({role}).empty());
    assert(reasonOf({Role::Red, Role::Green, Role::Blue}).empty());
    assert(reasonOf({Role::Alpha, Role::Blue, Role::Green, Role::Red}).empty());
    assert(reasonOf({Role::ChromaRed, Role::Luma, Role::ChromaBlue}).empty());
    for (const auto& roles : std::vector<std::vector<Role>>{
             {Role::Mono, Role::Confidence}, {Role::Mono, Role::Mono, Role::Mono}, {Role::Red, Role::Green},
             {Role::Red, Role::Green, Role::Green}, {Role::Red, Role::Green, Role::Blue, Role::Blue},
             {Role::Luma, Role::ChromaBlue, Role::ChromaRed, Role::Alpha},
             {Role::CoordinateA, Role::CoordinateB, Role::CoordinateC}})
        assert(reasonOf(roles).find(refused) != std::string::npos);

    // The channels of a standard format are known without a declaration.
    GraphicsFrameBuilder builder;
    (void)builder.addImage("image", {bytes, 1, 1, static_cast<GraphicsPixelFormat>(0x021800B2U)}); // Coord3D_ABC8
    const auto frame = builder.publish();
    assert(!frame && std::string(frame.reason()).find(refused) != std::string::npos);
}

GraphicsSampleComponentLayout reportedRaster(const GraphicsFormatIdentity& format)
{
    GraphicsSampleComponentLayout layout;
    layout.format = format;
    layout.extent = GraphicsSampleExtent{2U, 1U};
    GraphicsSamplePartLayout part;
    part.kind = GraphicsSampleStorageKind::Raster;
    part.extent = layout.extent;
    layout.parts.push_back(part);
    return layout;
}

/** GigE Vision and PFNC share codes, but only for the same code one report can have the layout of the other. */
void gigeVisionSharesPfncFormats()
{
    using Identity = GraphicsFormatIdentity;
    const Identity reported{GraphicsFormatAuthority::GenTL, 0x01080001U, 1U, {}};
    auto layout = reportedRaster(reported);
    assert(graphicsChannelLayout(layout).problem != nullptr);

    layout.standardLayoutFormat = Identity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    const auto described = graphicsChannelLayout(layout);
    assert(described.problem == nullptr && described.channels.size() == 1U
        && described.channels.front().role == GraphicsChannelRole::Mono);

    layout.standardLayoutFormat->code = 0x01080008U; // BayerGR8
    assert(graphicsChannelLayout(layout).problem != nullptr);
    // A code that GigE Vision defines itself keeps its own layout.
    layout = reportedRaster({GraphicsFormatAuthority::GenTL, 0x010C0006U, 1U, {}});
    layout.standardLayoutFormat = Identity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
    assert(graphicsChannelLayout(layout).problem != nullptr);
}

/** A camera that sends JPEG still reports the format of its sensor. */
void compressedImageHasOneChannel()
{
    const std::uint8_t bytes[4]{0xFFU, 0xD8U, 0xFFU, 0xD9U};
    auto layout = reportedRaster({GraphicsFormatAuthority::GenTL, 0x02180014U, 4U, {}}); // RGB8
    layout.parts[0].kind = GraphicsSampleStorageKind::Encoded;
    layout.parts[0].encoding = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTLPayloadType, 5U, std::nullopt, {}};
    GraphicsFrameBuilder builder;
    const auto image = builder.addImage("image", builder.addSourceComponent("source", layout, {{bytes, 4U}}));
    assert(image->channels[0] && !image->channels[1]);
    assert(builder.publish());
}
} // namespace

int main()
{
    calibrationIsAppliedWhenReading();
    largeNumbersStayDistinct();
    numbersKeepTheirValue();
    invalidIntegersAreComparedExactly();
    calibrationReadsTheExactInteger();
    valuesThatAreNotFiniteAreInvalid();
    validityChannelDecides();
    marksThatAreNotFiniteAreNotValid();
    unreadableFieldsTellWhy();
    channelsOfOneComponentAreIndependent();
    refusedDeclarations();
    declaredChannelsCount();
    laterDescriptionsAreKept();
    declaredMosaicIsKept();
    editsKeepTheBitsOfTheSensor();
    imagesHaveWholeColors();
    gigeVisionSharesPfncFormats();
    compressedImageHasOneChannel();
}
