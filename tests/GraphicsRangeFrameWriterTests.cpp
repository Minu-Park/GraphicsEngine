#include "graphics/data/GraphicsRangeFrameWriter.h"
#include "engine/io/GraphicsSceneFileIO.h"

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
    std::size_t requestedBytes = 0;
    GraphicsRangeFrameWriter refused(layout, [&](std::size_t bytes) {
        requestedBytes = bytes;
        return std::shared_ptr<std::uint8_t>();
    });
    QVERIFY(!refused.isValid());
    QCOMPARE(refused.failure(), GraphicsRangeFrameWriterFailure::StorageRefused);
    QCOMPARE(refused.blockBytes(), requestedBytes);
    QVERIFY(requestedBytes > 4U * sizeof(float));
    QVERIFY(refused.zData() == nullptr);
    const RangeFrame frame = refused.takeFrame();
    QVERIFY(!frame.isValid());
    QVERIFY(frame.zValues.empty());

    GraphicsRangeFrameLayout invalid;
    invalid.width = 0;
    invalid.height = 2;
    GraphicsRangeFrameWriter empty(invalid);
    QVERIFY(!empty.isValid());
    QCOMPARE(empty.failure(), GraphicsRangeFrameWriterFailure::InvalidDimensions);

    invalid.width = (std::numeric_limits<int>::max)();
    auto requests = 0;
    GraphicsRangeFrameWriter tooLarge(invalid, [&](std::size_t) {
        ++requests;
        return std::shared_ptr<std::uint8_t>();
    });
    QCOMPARE(tooLarge.failure(), GraphicsRangeFrameWriterFailure::SizeLimitExceeded);
    QCOMPARE(requests, 0);

    GraphicsRangeFrameWriter misaligned(layout, [&](std::size_t bytes) {
        auto destination = std::shared_ptr<std::uint8_t>(new std::uint8_t[bytes + 1U],
            std::default_delete<std::uint8_t[]>());
        return std::shared_ptr<std::uint8_t>(destination, destination.get() + 1U);
    });
    QCOMPARE(misaligned.failure(), GraphicsRangeFrameWriterFailure::MisalignedStorage);
    QVERIFY(misaligned.zData() == nullptr);

    GraphicsRangeFrameWriter valid(layout);
    QCOMPARE(valid.blockBytes(), requestedBytes);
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
    // The worker publishes a frame in place by matching the stored spans against
    // the real range codec. Every later array must be encoded from the same
    // pointer the writer exposed, otherwise the worker falls back to a copy.
    const GraphicsRangeFrameLayout layout = allChannels(3, 2);
    GraphicsRangeFrameWriter writer(layout);
    QVERIFY(writer.isValid());
    const std::size_t count = writer.sampleCount();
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

    GraphicsFrame frame;
    frame.addRange("range", writer.takeFrame(), "Range");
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
    const qint64 zOffset = offsetOf(writer.zData());
    QVERIFY(zOffset >= 0);
    const auto inPlace = [&](const void* pointer) {
        const qint64 offset = offsetOf(pointer);
        return offset >= 0
            && offset - zOffset
                == reinterpret_cast<const std::uint8_t*>(pointer)
                    - reinterpret_cast<const std::uint8_t*>(writer.zData());
    };
    QVERIFY(inPlace(writer.zData()));
    QVERIFY(inPlace(writer.xData()));
    QVERIFY(inPlace(writer.yData()));
    QVERIFY(inPlace(writer.validMaskData()));
    QVERIFY(inPlace(writer.intensityValidMaskData()));
    QVERIFY(inPlace(writer.confidenceValidMaskData()));
    QVERIFY(inPlace(writer.intensityData()));
    QVERIFY(inPlace(writer.confidenceData()));
    QVERIFY(inPlace(writer.rangeRawData()));
    QVERIFY(inPlace(writer.intensityRawData()));
    QVERIFY(inPlace(writer.confidenceRawData()));
    QVERIFY(inPlace(writer.rgbData()));
}
QTEST_MAIN(GraphicsRangeFrameWriterTests)

#include "GraphicsRangeFrameWriterTests.moc"
