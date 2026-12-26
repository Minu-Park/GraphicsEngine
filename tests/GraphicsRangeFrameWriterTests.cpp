#include "graphics/data/GraphicsRangeFrameWriter.h"
#include "engine/io/GraphicsSceneFileIO.h"
#include "engine/GraphicsImageWriter.h"

#include <QBuffer>
#include <QFile>

#include <QtTest/QtTest>

#include <QIODevice>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace
{
/** Records the source pointer and stream position of every codec write. */
class RecordingDevice final : public QIODevice
{
public:
    struct Write
    {
        qint64 position = 0;
        const char* data = nullptr;
        qint64 size = 0;
    };

    RecordingDevice() { open(QIODevice::WriteOnly); }
    qint64 size() const override { return _size; }
    bool seek(qint64 position) override
    {
        return position >= 0 && position <= _size && QIODevice::seek(position);
    }
    std::vector<Write> writes;

protected:
    qint64 readData(char*, qint64) override { return -1; }
    qint64 writeData(const char* data, qint64 count) override
    {
        if (count < 0) return -1;
        writes.push_back({pos(), data, count});
        _size = std::max(_size, pos() + count);
        return count;
    }

private:
    qint64 _size = 0;
};

class RecordingAllocator final : public GraphicsFrameAllocator
{
public:
    class HeapOwnedAllocation final : public GraphicsAllocation
    {
    public:
        static GraphicsAllocation* create(const std::size_t bytes) noexcept
        {
            auto* raw = new (std::nothrow) std::uint8_t[bytes];
            if (!raw) return nullptr;
            return new (std::nothrow) HeapOwnedAllocation(raw, bytes);
        }

    private:
        HeapOwnedAllocation(std::uint8_t* raw, const std::size_t bytes) noexcept
            : GraphicsAllocation(reinterpret_cast<std::byte*>(raw), bytes,
                                 GraphicsAllocationOrigin::Managed, 1U, GraphicsAllocationState::Writable)
            , m_raw(raw)
        {
        }
        void destroy() noexcept override
        {
            delete[] m_raw;
            delete this;
        }
        std::uint8_t* m_raw;
    };

    GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes, const std::size_t) noexcept override
    {
        ++calls;
        requested = bytes;
        if (refuse) return GraphicsFrameError::Capacity;
        if (misalign)
        {
            auto* raw = new (std::nothrow) std::uint8_t[bytes + 1U];
            if (!raw) return GraphicsFrameError::Allocation;
            return GraphicsAllocationSlice{GraphicsAllocationRef::adoptNew(new MisalignedAllocation(raw, bytes)), 0U, bytes};
        }
        auto* alloc = HeapOwnedAllocation::create(bytes);
        if (!alloc) return GraphicsFrameError::Allocation;
        return GraphicsAllocationSlice{GraphicsAllocationRef::adoptNew(alloc), 0U, bytes};
    }

    std::size_t calls = 0U;
    std::size_t requested = 0U;
    bool refuse = false;
    bool misalign = false;

private:
    class MisalignedAllocation final : public GraphicsAllocation
    {
    public:
        MisalignedAllocation(std::uint8_t* raw, const std::size_t bytes) noexcept
            : GraphicsAllocation(reinterpret_cast<std::byte*>(raw + 1U), bytes,
                                 GraphicsAllocationOrigin::Managed, 1U, GraphicsAllocationState::Writable)
            , m_raw(raw)
        {
        }
        void destroy() noexcept override
        {
            delete[] m_raw;
            delete this;
        }
        std::uint8_t* m_raw;
    };
};

GraphicsRangeFrameLayout allChannels(const int width, const int height)
{
    GraphicsRangeFrameLayout layout;
    layout.width = width;
    layout.height = height;
    layout.channels.x = true;
    layout.channels.y = true;
    layout.channels.validMask = true;
    layout.channels.intensityValidMask = true;
    layout.channels.confidenceValidMask = true;
    layout.channels.intensity = true;
    layout.channels.confidence = true;
    layout.channels.rangeRaw = true;
    layout.channels.intensityRaw = true;
    layout.channels.confidenceRaw = true;
    layout.channels.rgb = true;
    return layout;
}


template <typename T>
bool aligned(const T* pointer) noexcept
{
    return reinterpret_cast<std::uintptr_t>(pointer) % alignof(T) == 0U;
}
}

class GraphicsRangeFrameWriterTests final : public QObject
{
    Q_OBJECT

private slots:
    void writerSerializationGolden();
    void layoutMatchesEncodedRangeArrayOffsets();
    void providedStorageHoldsEveryChannelExactlyOnce();
    void ordinaryMemoryFallbackStaysAligned();
    void refusedStorageDropsTheFrame();
    void rawImportsNormalizeByteOrder();
    void plannedChannelsFollowEncodedOrder();
};

void GraphicsRangeFrameWriterTests::writerSerializationGolden()
{
    GraphicsFrameAssembler builder;
    const std::uint8_t bytes8[] = {1, 2, 3, 4, 5, 6};
    const std::uint8_t bytes16[] = {1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 6, 0};
    for (int bits : {8, 16})
    {
        GraphicsImageWriterSource source;
        source.data = bits == 8 ? bytes8 : bytes16;
        source.size = bits == 8 ? sizeof(bytes8) : sizeof(bytes16);
        source.width = 3;
        source.height = 2;
        source.pixelFormat = bits == 8 ? GraphicsImagePixelFormat::Mono8 : GraphicsImagePixelFormat::Mono16;
        source.bitsPerPixel = bits;
        auto image = writeGraphicsImage(builder, source);
        QVERIFY(image.isValid());
        builder.addImage(bits == 8 ? "mono8" : "mono16", std::move(image));
    }
    GraphicsRangeFrameWriter writer(builder, allChannels(3, 2));
    QVERIFY(writer.isValid());
    for (std::size_t i = 0; i < writer.sampleCount(); ++i)
    {
        writer.zData()[i] = float(i + 1); writer.xData()[i] = float(i + 2); writer.yData()[i] = float(i + 3);
        writer.validMaskData()[i] = 1; writer.intensityValidMaskData()[i] = 1; writer.confidenceValidMaskData()[i] = 1;
        writer.intensityData()[i] = float(i + 4); writer.confidenceData()[i] = float(i + 5);
        writer.rangeRawData()[i] = std::uint16_t(i + 6); writer.intensityRawData()[i] = std::uint16_t(i + 7);
        writer.confidenceRawData()[i] = std::uint16_t(i + 8);
        for (std::size_t c = 0; c < 3; ++c) writer.rgbData()[3 * i + c] = std::uint8_t(i * 3 + c);
    }
    builder.addRange("range", writer.takeFrame());
    const auto frame = std::move(builder).publish().value();
    QByteArray encoded;
    QBuffer buffer(&encoded);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(GraphicsSceneFileIO::writeGraphicsFrame(frame, buffer).success);
    const QString path = QStringLiteral(GOLDEN_PATH);
    QFile golden(path);
    QVERIFY(golden.open(QIODevice::ReadOnly));
    // The header stores the running GraphicsEngine version (three uint16 after the
    // magic). Compare the layout independently of that version.
    constexpr int versionOffset = 5;
    constexpr int versionBytes = 6;
    QByteArray expected = golden.readAll();
    QVERIFY(expected.size() > versionOffset + versionBytes);
    expected.replace(versionOffset, versionBytes, encoded.mid(versionOffset, versionBytes));
    QCOMPARE(encoded, expected);
}


void GraphicsRangeFrameWriterTests::providedStorageHoldsEveryChannelExactlyOnce()
{
    auto allocator = std::make_shared<RecordingAllocator>();
    GraphicsFrameContext context(allocator);
    GraphicsFrameAssembler builder(context);
    GraphicsRangeFrameWriter writer(builder, allChannels(2, 2));
    QVERIFY(writer.isValid());
    QCOMPARE(builder.openWriteRegions(), std::size_t(1));
    QCOMPARE(allocator->calls, std::size_t(1));
    QCOMPARE(allocator->requested, writer.blockBytes());
    QCOMPARE(writer.sampleCount(), std::size_t(4));

    auto* const z = writer.zData();
    auto* const x = writer.xData();
    auto* const y = writer.yData();
    auto* const validMask = writer.validMaskData();
    auto* const intensityMask = writer.intensityValidMaskData();
    auto* const confidenceMask = writer.confidenceValidMaskData();
    auto* const intensity = writer.intensityData();
    auto* const confidence = writer.confidenceData();
    auto* const rangeRaw = writer.rangeRawData();
    auto* const intensityRaw = writer.intensityRawData();
    auto* const confidenceRaw = writer.confidenceRawData();
    auto* const rgb = writer.rgbData();
    QVERIFY(z && x && y && validMask && intensityMask && confidenceMask);
    QVERIFY(intensity && confidence && rangeRaw && intensityRaw && confidenceRaw && rgb);
    QVERIFY(aligned(z));
    QVERIFY(aligned(x));
    QVERIFY(aligned(y));
    QVERIFY(aligned(intensity));
    QVERIFY(aligned(confidence));
    QVERIFY(aligned(rangeRaw));
    QVERIFY(aligned(intensityRaw));
    QVERIFY(aligned(confidenceRaw));

    for (std::size_t index = 0U; index < 4U; ++index)
    {
        z[index] = static_cast<float>(index);
        x[index] = static_cast<float>(index + 10U);
        y[index] = static_cast<float>(index + 20U);
        intensity[index] = static_cast<float>(index + 30U);
        confidence[index] = static_cast<float>(index + 40U);
        validMask[index] = static_cast<std::uint8_t>(index % 2U);
        intensityMask[index] = 1U;
        confidenceMask[index] = static_cast<std::uint8_t>(index == 3U);
        rangeRaw[index] = static_cast<std::uint16_t>(index + 50U);
        intensityRaw[index] = static_cast<std::uint16_t>(index + 60U);
        confidenceRaw[index] = static_cast<std::uint16_t>(index + 70U);
        rgb[index * 3U] = static_cast<std::uint8_t>(index);
        rgb[index * 3U + 1U] = static_cast<std::uint8_t>(index + 1U);
        rgb[index * 3U + 2U] = static_cast<std::uint8_t>(index + 2U);
    }

    const RangeFrame frame = writer.takeFrame();
    QCOMPARE(builder.openWriteRegions(), std::size_t(0));
    QVERIFY(writer.zData() == nullptr);
    QVERIFY(frame.isValid());
    QCOMPARE(frame.zValues.size(), std::size_t(4));
    QCOMPARE(frame.xValues.allocation(), frame.zValues.allocation());
    QCOMPARE(frame.intensity.allocation(), frame.zValues.allocation());
    QCOMPARE(frame.rangeRaw.allocation(), frame.zValues.allocation());
    QCOMPARE(frame.rgb.allocation(), frame.zValues.allocation());
    QVERIFY(frame.zValues.data() == z);
    QVERIFY(frame.xValues.data() == x);
    QVERIFY(frame.rangeRaw.data() == rangeRaw);
    QCOMPARE(frame.zValues[3], 3.0F);
    QCOMPARE(frame.xValues[2], 12.0F);
    QCOMPARE(frame.validMask[1], std::uint8_t(1));
    QCOMPARE(frame.rangeRaw[2], std::uint16_t(52));
    QCOMPARE(frame.confidenceRaw[3], std::uint16_t(73));
    QCOMPARE(frame.rgb[5], std::uint8_t(3));

    // A second frame from the same writer keeps sharing the sealed span.
    const RangeFrame second = writer.takeFrame();
    QVERIFY(second.zValues.data() == z);
    QCOMPARE(allocator->calls, std::size_t(1));
}

void GraphicsRangeFrameWriterTests::ordinaryMemoryFallbackStaysAligned()
{
    GraphicsRangeFrameLayout layout;
    layout.width = 3;
    layout.height = 1;
    layout.channels.validMask = true;
    layout.channels.intensity = true;

    GraphicsFrameAssembler builder;
    GraphicsRangeFrameWriter writer(builder, layout);
    QVERIFY(writer.isValid());
    auto* const z = writer.zData();
    auto* const intensity = writer.intensityData();
    auto* const mask = writer.validMaskData();
    QVERIFY(z && intensity && mask);
    QVERIFY(aligned(z));
    QVERIFY(aligned(intensity));
    z[0] = 1.5F;
    intensity[2] = 2.5F;
    mask[1] = 0U;

    const RangeFrame frame = writer.takeFrame();
    QVERIFY(frame.isValid());
    QCOMPARE(frame.intensity.allocation(), frame.zValues.allocation());
    QCOMPARE(frame.zValues[0], 1.5F);
    QCOMPARE(frame.intensity[2], 2.5F);
    QCOMPARE(frame.validMask[1], std::uint8_t(0));
    QVERIFY(frame.xValues.empty());
    QVERIFY(frame.rangeRaw.empty());
}

void GraphicsRangeFrameWriterTests::refusedStorageDropsTheFrame()
{
    GraphicsRangeFrameLayout layout;
    layout.width = 2;
    layout.height = 2;
    auto allocator = std::make_shared<RecordingAllocator>();
    allocator->refuse = true;
    GraphicsFrameContext context(allocator);
    GraphicsFrameAssembler refusedBuilder(context);
    GraphicsRangeFrameWriter refused(refusedBuilder, layout);
    QVERIFY(!refused.isValid());
    QCOMPARE(refused.failure(), GraphicsRangeFrameWriterFailure::StorageRefused);
    QCOMPARE(refused.blockBytes(), allocator->requested);
    const auto plan = planGraphicsRangeWrite(layout);
    QVERIFY(plan);
    QCOMPARE(allocator->requested, plan.value().totalBytes);
    QVERIFY(refused.zData() == nullptr);
    const RangeFrame frame = refused.takeFrame();
    QVERIFY(!frame.isValid());
    QVERIFY(frame.zValues.empty());

    GraphicsRangeFrameLayout invalid;
    invalid.width = 0;
    invalid.height = 2;
    GraphicsFrameAssembler emptyBuilder;
    GraphicsRangeFrameWriter empty(emptyBuilder, invalid);
    QVERIFY(!empty.isValid());
    QCOMPARE(empty.failure(), GraphicsRangeFrameWriterFailure::InvalidDimensions);

    invalid.width = (std::numeric_limits<int>::max)();
    allocator->calls = 0;
    GraphicsRangeFrameWriter tooLarge(refusedBuilder, invalid);
    QCOMPARE(tooLarge.failure(), GraphicsRangeFrameWriterFailure::SizeLimitExceeded);
    QCOMPARE(allocator->calls, std::size_t(0));

    allocator->refuse = false;
    allocator->misalign = true;
    GraphicsRangeFrameWriter misaligned(refusedBuilder, layout);
    QCOMPARE(misaligned.failure(), GraphicsRangeFrameWriterFailure::StorageRefused);
    QVERIFY(misaligned.zData() == nullptr);
    QCOMPARE(refusedBuilder.openWriteRegions(), std::size_t(0));

    GraphicsFrameAssembler validBuilder;
    GraphicsRangeFrameWriter valid(validBuilder, layout);
    QCOMPARE(valid.blockBytes(), allocator->requested);
    QCOMPARE(valid.failure(), GraphicsRangeFrameWriterFailure::None);
    QVERIFY(valid.zData() != nullptr);
}

void GraphicsRangeFrameWriterTests::rawImportsNormalizeByteOrder()
{
    GraphicsRangeFrameLayout layout;
    layout.width = 3;
    layout.height = 1;
    layout.channels.rangeRaw = true;
    layout.channels.intensityRaw = true;

    GraphicsFrameAssembler builder;
    GraphicsRangeFrameWriter writer(builder, layout);
    QVERIFY(writer.isValid());
    const std::uint8_t bigEndian[] = {0x01, 0x02, 0x11, 0x22, 0xFF, 0xFE};
    const std::uint8_t littleEndian[] = {0x02, 0x01, 0x22, 0x11, 0xFE, 0xFF};
    QVERIFY(writer.writeRangeRaw(bigEndian, GraphicsSampleByteOrder::BigEndian));
    QVERIFY(writer.writeIntensityRaw(littleEndian, GraphicsSampleByteOrder::LittleEndian));
    // A producer may not know the source byte order. Retain the raw source elsewhere;
    // a typed 16-bit import must not guess an interpretation or replace existing values.
    QVERIFY(!writer.writeRangeRaw(littleEndian, GraphicsSampleByteOrder::Unspecified));
    QVERIFY(!writer.writeIntensityRaw(bigEndian, GraphicsSampleByteOrder::NotApplicable));
    QVERIFY(!writer.writeConfidenceRaw(bigEndian, GraphicsSampleByteOrder::BigEndian));

    const RangeFrame frame = writer.takeFrame();
    QVERIFY(frame.isValid());
    QCOMPARE(frame.rangeRaw.size(), std::size_t(3));
    QCOMPARE(frame.rangeRaw[0], std::uint16_t(0x0102));
    QCOMPARE(frame.rangeRaw[1], std::uint16_t(0x1122));
    QCOMPARE(frame.rangeRaw[2], std::uint16_t(0xFFFE));
    QCOMPARE(frame.intensityRaw[0], std::uint16_t(0x0102));
    QCOMPARE(frame.intensityRaw[1], std::uint16_t(0x1122));
    QCOMPARE(frame.intensityRaw[2], std::uint16_t(0xFFFE));
    QVERIFY(frame.confidenceRaw.empty());

    // A host-order copy of the same values stays byte-identical.
    GraphicsFrameAssembler hostBuilder;
    GraphicsRangeFrameWriter hostWriter(hostBuilder, layout);
    QVERIFY(hostWriter.writeRangeRaw(littleEndian, GraphicsSampleByteOrder::LittleEndian));
    const RangeFrame host = hostWriter.takeFrame();
    QVERIFY(std::memcmp(frame.rangeRaw.data(), host.rangeRaw.data(),
        frame.rangeRaw.size() * sizeof(std::uint16_t)) == 0);
}

void GraphicsRangeFrameWriterTests::plannedChannelsFollowEncodedOrder()
{
    const auto plan = planGraphicsRangeWrite(allChannels(3, 1));
    QVERIFY(plan);
    const auto& p = plan.value();
    const GraphicsRangeWriteLayout::Channel* channels[] = {
        &p.z, &p.x, &p.y, &p.validMask, &p.intensityValidMask,
        &p.confidenceValidMask, &p.intensity, &p.confidence,
        &p.rangeRaw, &p.intensityRaw, &p.confidenceRaw, &p.rgb};
    const std::size_t alignments[] = {alignof(float), alignof(float), alignof(float),
        alignof(std::uint8_t), alignof(std::uint8_t), alignof(std::uint8_t),
        alignof(float), alignof(float), alignof(std::uint16_t), alignof(std::uint16_t),
        alignof(std::uint16_t), alignof(std::uint8_t)};
    std::size_t cursor = 0;
    std::size_t index = 0;
    for (const auto* channel : channels) {
        QCOMPARE(channel->alignment, alignments[index++]);
        QVERIFY(channel->present);
        if (index > 1U) cursor += 9U;
        const auto padding = (channel->alignment - cursor % channel->alignment) % channel->alignment;
        QCOMPARE(channel->offset, cursor + padding);
        QCOMPARE(channel->offset % channel->alignment, std::size_t{0});
        cursor = channel->offset + channel->bytes;
    }
    QCOMPARE(cursor, p.totalBytes);
    auto allocator = std::make_shared<RecordingAllocator>();
    GraphicsFrameContext context(allocator);
    GraphicsFrameAssembler builder(context);
    // The layout constructor reserves exactly the planned block.
    GraphicsRangeFrameWriter writer(builder, allChannels(3, 1));
    QVERIFY(writer.isValid());
    QCOMPARE(allocator->requested, p.totalBytes);
    GraphicsRangeFrameLayout invalid;
    QCOMPARE(planGraphicsRangeWrite(invalid).error(), GraphicsFrameError::InvalidInput);
    invalid.width = (std::numeric_limits<int>::max)();
    invalid.height = (std::numeric_limits<int>::max)();
    QCOMPARE(planGraphicsRangeWrite(invalid).error(), GraphicsFrameError::Capacity);
}
void GraphicsRangeFrameWriterTests::layoutMatchesEncodedRangeArrayOffsets()
{
    // The worker publishes a frame in place by matching the stored spans against
    // the real range codec. Every later array must be encoded from the same
    // pointer the writer exposed, otherwise the worker falls back to a copy.
    const GraphicsRangeFrameLayout layout = allChannels(3, 2);
    GraphicsFrameAssembler builder;
    GraphicsRangeFrameWriter writer(builder, layout);
    QVERIFY(writer.isValid());
    const std::size_t count = writer.sampleCount();
    const float* const zPtr = writer.zData();
    const float* const xPtr = writer.xData();
    const float* const yPtr = writer.yData();
    const std::uint8_t* const validMaskPtr = writer.validMaskData();
    const std::uint8_t* const intensityValidMaskPtr = writer.intensityValidMaskData();
    const std::uint8_t* const confidenceValidMaskPtr = writer.confidenceValidMaskData();
    const float* const intensityPtr = writer.intensityData();
    const float* const confidencePtr = writer.confidenceData();
    const std::uint16_t* const rangeRawPtr = writer.rangeRawData();
    const std::uint16_t* const intensityRawPtr = writer.intensityRawData();
    const std::uint16_t* const confidenceRawPtr = writer.confidenceRawData();
    const std::uint8_t* const rgbPtr = writer.rgbData();
    for (std::size_t index = 0U; index < count; ++index)
    {
        writer.zData()[index] = static_cast<float>(index);
        writer.xData()[index] = static_cast<float>(index + 1U);
        writer.yData()[index] = static_cast<float>(index + 2U);
        writer.validMaskData()[index] = 1U;
        writer.intensityValidMaskData()[index] = 1U;
        writer.confidenceValidMaskData()[index] = 1U;
        writer.intensityData()[index] = static_cast<float>(index + 3U);
        writer.confidenceData()[index] = static_cast<float>(index + 4U);
        writer.rangeRawData()[index] = static_cast<std::uint16_t>(index);
        writer.intensityRawData()[index] = static_cast<std::uint16_t>(index);
        writer.confidenceRawData()[index] = static_cast<std::uint16_t>(index);
        writer.rgbData()[index * 3U] = static_cast<std::uint8_t>(index);
        writer.rgbData()[index * 3U + 1U] = static_cast<std::uint8_t>(index + 1U);
        writer.rgbData()[index * 3U + 2U] = static_cast<std::uint8_t>(index + 2U);
    }

    builder.addRange("range", writer.takeFrame(), "Range");
    const GraphicsFrame frame = std::move(builder).publish().value();
    RecordingDevice device;
    const auto result = GraphicsSceneFileIO::writeGraphicsFrame(frame, device);
    QVERIFY(result.success);

    const auto offsetOf = [&device](const void* pointer) {
        const auto* bytes = static_cast<const char*>(pointer);
        for (const auto& write : device.writes)
        {
            if (write.data == bytes) return write.position;
        }
        return qint64(-1);
    };
    const qint64 zOffset = offsetOf(zPtr);
    QVERIFY(zOffset >= 0);
    const auto inPlace = [&](const void* pointer) {
        const qint64 offset = offsetOf(pointer);
        return offset >= 0
            && offset - zOffset
                == reinterpret_cast<const std::uint8_t*>(pointer)
                    - reinterpret_cast<const std::uint8_t*>(zPtr);
    };
    QVERIFY(inPlace(zPtr));
    QVERIFY(inPlace(xPtr));
    QVERIFY(inPlace(yPtr));
    QVERIFY(inPlace(validMaskPtr));
    QVERIFY(inPlace(intensityValidMaskPtr));
    QVERIFY(inPlace(confidenceValidMaskPtr));
    QVERIFY(inPlace(intensityPtr));
    QVERIFY(inPlace(confidencePtr));
    QVERIFY(inPlace(rangeRawPtr));
    QVERIFY(inPlace(intensityRawPtr));
    QVERIFY(inPlace(confidenceRawPtr));
    QVERIFY(inPlace(rgbPtr));
}
QTEST_MAIN(GraphicsRangeFrameWriterTests)

#include "GraphicsRangeFrameWriterTests.moc"
