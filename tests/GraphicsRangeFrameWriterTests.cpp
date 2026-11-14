#include "graphics/data/GraphicsRangeFrameWriter.h"

#include <QtTest/QtTest>

#include <QBuffer>
#include <QDataStream>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace
{
struct RecordingStorage
{
    std::size_t calls = 0U;
    std::size_t requested = 0U;
    std::vector<std::shared_ptr<std::uint8_t>> blocks;

    GraphicsRangeFrameStorage function()
    {
        return [this](const std::size_t bytes)
        {
            ++calls;
            requested = bytes;
            auto block = std::shared_ptr<std::uint8_t>(
                new std::uint8_t[bytes], std::default_delete<std::uint8_t[]>());
            blocks.push_back(block);
            return block;
        };
    }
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
qsizetype writeEncodedArray(QDataStream& stream, const std::size_t count)
{
    stream << quint64(count);
    const qint64 position = stream.device()->pos();
    const auto alignment = static_cast<qint64>(alignof(T));
    const auto padding = static_cast<quint8>((alignment - (position + 1) % alignment) % alignment);
    stream << padding;
    static const char zeros[alignof(std::max_align_t)] = {};
    if (padding != 0)
    {
        stream.writeRawData(zeros, padding);
    }
    const qsizetype offset = stream.device()->pos();
    const std::vector<std::uint8_t> values(count * sizeof(T), 0U);
    stream.writeRawData(reinterpret_cast<const char*>(values.data()),
        static_cast<int>(values.size()));
    return offset;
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
    void providedStorageHoldsEveryChannelExactlyOnce();
    void ordinaryMemoryFallbackStaysAligned();
    void refusedStorageDropsTheFrame();
    void rawImportsNormalizeByteOrder();
    void layoutMatchesEncodedRangeArrayOffsets();
};

void GraphicsRangeFrameWriterTests::providedStorageHoldsEveryChannelExactlyOnce()
{
    RecordingStorage storage;
    GraphicsRangeFrameWriter writer(allChannels(2, 2), storage.function());
    QVERIFY(writer.isValid());
    QCOMPARE(storage.calls, std::size_t(1));
    QCOMPARE(storage.requested, writer.blockBytes());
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
    QVERIFY(frame.isValid());
    QCOMPARE(frame.zValues.size(), std::size_t(4));
    QVERIFY(frame.zValues.isBorrowed());
    QVERIFY(frame.xValues.isBorrowed());
    QVERIFY(frame.intensity.isBorrowed());
    QVERIFY(frame.rangeRaw.isBorrowed());
    QVERIFY(frame.rgb.isBorrowed());
    QVERIFY(frame.zValues.data() == z);
    QVERIFY(frame.xValues.data() == x);
    QVERIFY(frame.rangeRaw.data() == rangeRaw);
    QCOMPARE(frame.zValues[3], 3.0F);
    QCOMPARE(frame.xValues[2], 12.0F);
    QCOMPARE(frame.validMask[1], std::uint8_t(1));
    QCOMPARE(frame.rangeRaw[2], std::uint16_t(52));
    QCOMPARE(frame.confidenceRaw[3], std::uint16_t(73));
    QCOMPARE(frame.rgb[5], std::uint8_t(3));

    // A second frame from the same writer keeps borrowing the one block.
    const RangeFrame second = writer.takeFrame();
    QVERIFY(second.zValues.data() == z);
    QCOMPARE(storage.calls, std::size_t(1));
}

void GraphicsRangeFrameWriterTests::ordinaryMemoryFallbackStaysAligned()
{
    GraphicsRangeFrameLayout layout;
    layout.width = 3;
    layout.height = 1;
    layout.channels.validMask = true;
    layout.channels.intensity = true;

    GraphicsRangeFrameWriter writer(layout);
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
    QVERIFY(frame.zValues.isBorrowed());
    QVERIFY(frame.intensity.isBorrowed());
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
    GraphicsRangeFrameWriter refused(layout,
        [](std::size_t) { return std::shared_ptr<std::uint8_t>(); });
    QVERIFY(!refused.isValid());
    QVERIFY(refused.zData() == nullptr);
    const RangeFrame frame = refused.takeFrame();
    QVERIFY(!frame.isValid());
    QVERIFY(frame.zValues.empty());

    GraphicsRangeFrameLayout invalid;
    invalid.width = 0;
    invalid.height = 2;
    GraphicsRangeFrameWriter empty(invalid);
    QVERIFY(!empty.isValid());
}

void GraphicsRangeFrameWriterTests::rawImportsNormalizeByteOrder()
{
    GraphicsRangeFrameLayout layout;
    layout.width = 3;
    layout.height = 1;
    layout.channels.rangeRaw = true;
    layout.channels.intensityRaw = true;

    GraphicsRangeFrameWriter writer(layout);
    QVERIFY(writer.isValid());
    const std::uint8_t bigEndian[] = {0x01, 0x02, 0x11, 0x22, 0xFF, 0xFE};
    const std::uint8_t littleEndian[] = {0x02, 0x01, 0x22, 0x11, 0xFE, 0xFF};
    QVERIFY(writer.writeRangeRaw(bigEndian, GraphicsSampleByteOrder::BigEndian));
    QVERIFY(writer.writeIntensityRaw(littleEndian, GraphicsSampleByteOrder::LittleEndian));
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
    GraphicsRangeFrameWriter hostWriter(layout);
    QVERIFY(hostWriter.writeRangeRaw(littleEndian, GraphicsSampleByteOrder::LittleEndian));
    const RangeFrame host = hostWriter.takeFrame();
    QVERIFY(std::memcmp(frame.rangeRaw.data(), host.rangeRaw.data(),
        frame.rangeRaw.size() * sizeof(std::uint16_t)) == 0);
}

void GraphicsRangeFrameWriterTests::layoutMatchesEncodedRangeArrayOffsets()
{
    // The worker publishes a frame in place by matching the first sample span,
    // so every later array must sit at the same offset the range codec writes.
    const GraphicsRangeFrameLayout layout = allChannels(3, 2);
    GraphicsRangeFrameWriter writer(layout);
    QVERIFY(writer.isValid());
    const std::size_t count = writer.sampleCount();

    QByteArray bytes;
    QBuffer buffer(&bytes);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QDataStream stream(&buffer);
    stream.setVersion(QDataStream::Qt_6_4);
    stream.setByteOrder(QDataStream::LittleEndian);
    const char prelude[13] = {};
    stream.writeRawData(prelude, 13);

    const qsizetype zOffset = writeEncodedArray<float>(stream, count);
    const qsizetype xOffset = writeEncodedArray<float>(stream, count);
    const qsizetype yOffset = writeEncodedArray<float>(stream, count);
    const qsizetype validMaskOffset = writeEncodedArray<std::uint8_t>(stream, count);
    const qsizetype intensityMaskOffset = writeEncodedArray<std::uint8_t>(stream, count);
    const qsizetype confidenceMaskOffset = writeEncodedArray<std::uint8_t>(stream, count);
    const qsizetype intensityOffset = writeEncodedArray<float>(stream, count);
    const qsizetype confidenceOffset = writeEncodedArray<float>(stream, count);
    const qsizetype rangeRawOffset = writeEncodedArray<std::uint16_t>(stream, count);
    const qsizetype intensityRawOffset = writeEncodedArray<std::uint16_t>(stream, count);
    const qsizetype confidenceRawOffset = writeEncodedArray<std::uint16_t>(stream, count);
    const qsizetype rgbOffset = writeEncodedArray<std::uint8_t>(stream, count * 3U);

    const auto relative = [zOffset](const qsizetype offset) {
        return static_cast<std::ptrdiff_t>(offset - zOffset);
    };
    const auto blockOffset = [&writer](const void* pointer) {
        return static_cast<const std::uint8_t*>(pointer)
            - reinterpret_cast<const std::uint8_t*>(writer.zData());
    };
    QCOMPARE(blockOffset(writer.xData()), relative(xOffset));
    QCOMPARE(blockOffset(writer.yData()), relative(yOffset));
    QCOMPARE(blockOffset(writer.validMaskData()), relative(validMaskOffset));
    QCOMPARE(blockOffset(writer.intensityValidMaskData()), relative(intensityMaskOffset));
    QCOMPARE(blockOffset(writer.confidenceValidMaskData()), relative(confidenceMaskOffset));
    QCOMPARE(blockOffset(writer.intensityData()), relative(intensityOffset));
    QCOMPARE(blockOffset(writer.confidenceData()), relative(confidenceOffset));
    QCOMPARE(blockOffset(writer.rangeRawData()), relative(rangeRawOffset));
    QCOMPARE(blockOffset(writer.intensityRawData()), relative(intensityRawOffset));
    QCOMPARE(blockOffset(writer.confidenceRawData()), relative(confidenceRawOffset));
    QCOMPARE(blockOffset(writer.rgbData()), relative(rgbOffset));
    QVERIFY(zOffset >= 0);
}

QTEST_MAIN(GraphicsRangeFrameWriterTests)

#include "GraphicsRangeFrameWriterTests.moc"
