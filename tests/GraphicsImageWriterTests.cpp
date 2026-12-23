#include "engine/GraphicsImageWriter.h"

#include <QtTest/QtTest>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

namespace
{
std::atomic<std::size_t> g_allocations{0};
}

void* operator new(std::size_t size)
{
    ++g_allocations;
    if (void* pointer = std::malloc(size == 0U ? 1U : size))
    {
        return pointer;
    }
    throw std::bad_alloc();
}

void* operator new[](std::size_t size)
{
    return ::operator new(size);
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    ++g_allocations;
    return std::malloc(size == 0U ? 1U : size);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    return ::operator new(size, std::nothrow);
}

void operator delete(void* pointer) noexcept
{
    std::free(pointer);
}

void operator delete[](void* pointer) noexcept
{
    std::free(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept
{
    std::free(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept
{
    std::free(pointer);
}

void operator delete(void* pointer, const std::nothrow_t&) noexcept
{
    std::free(pointer);
}

void operator delete[](void* pointer, const std::nothrow_t&) noexcept
{
    std::free(pointer);
}

namespace
{
std::vector<std::uint8_t> makeBytes(const std::size_t size)
{
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t index = 0U; index < size; ++index)
    {
        bytes[index] = static_cast<std::uint8_t>((index * 37U + 11U) & 0xffU);
    }
    return bytes;
}

std::vector<std::uint8_t> swapRows(
    std::vector<std::uint8_t> bytes,
    const int height,
    const int stride,
    const std::size_t word)
{
    for (int row = 0; row < height; ++row)
    {
        const std::size_t rowStart = static_cast<std::size_t>(row) * static_cast<std::size_t>(stride);
        if (rowStart >= bytes.size())
        {
            break;
        }
        const std::size_t rowBytes = std::min(
            static_cast<std::size_t>(stride), bytes.size() - rowStart);
        for (std::size_t offset = 0U; offset + word <= rowBytes; offset += word)
        {
            std::reverse(bytes.begin() + static_cast<std::ptrdiff_t>(rowStart + offset),
                bytes.begin() + static_cast<std::ptrdiff_t>(rowStart + offset + word));
        }
    }
    return bytes;
}

void shiftSamples(std::vector<std::uint8_t>& bytes, const int declaredMonoSourceBits)
{
    const int shift = 16 - declaredMonoSourceBits;
    for (std::size_t offset = 0U; offset + 2U <= bytes.size(); offset += 2U)
    {
        std::uint16_t value = 0U;
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        value = static_cast<std::uint16_t>(value >> shift);
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    }
}

std::vector<std::uint8_t> narrowSamples(
    const std::vector<std::uint16_t>& samples,
    const int width,
    const int height)
{
    std::vector<std::uint8_t> bytes(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0U);
    for (std::size_t index = 0U; index < std::min(samples.size(), bytes.size()); ++index)
    {
        bytes[index] = static_cast<std::uint8_t>(std::min<std::uint16_t>(samples[index], 255U));
    }
    return bytes;
}

GraphicsImageWriterSource baseSource(
    const std::uint8_t* data,
    const std::size_t size,
    const int width,
    const int height,
    const int stride,
    const GraphicsImagePixelFormat format)
{
    GraphicsImageWriterSource source;
    source.data = data;
    source.size = size;
    source.width = width;
    source.height = height;
    source.stride = stride;
    source.pixelFormat = format;
    source.bitsPerPixel = GraphicsImageValidation::packedBitsPerPixel(format);
    source.sourceFormat = 0x01080001;
    source.bitAlignment = GraphicsImageBitAlignment::Packed;
    source.frameSequence = 7U;
    return source;
}

void verifyBytes(const GraphicsImage& image, const std::vector<std::uint8_t>& expected)
{
    QVERIFY(image.isValid());
    QCOMPARE(image.pixels.size(), expected.size());
    QVERIFY(std::memcmp(image.data(), expected.data(), expected.size()) == 0);
}

class RefusingAllocator final : public GraphicsFrameAllocator
{
public:
    GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes, const std::size_t) noexcept override
    {
        ++requests;
        lastRequested = bytes;
        return GraphicsFrameError::Capacity;
    }

    std::size_t requests = 0U;
    std::size_t lastRequested = 0U;
};

class FixedBufferAllocator final : public GraphicsFrameAllocator
{
public:
    class FixedAllocation final : public GraphicsAllocation
    {
    public:
        explicit FixedAllocation(std::uint8_t* buffer, const std::size_t bytes) noexcept
            : GraphicsAllocation(reinterpret_cast<std::byte*>(buffer), bytes,
                                 GraphicsAllocationOrigin::Managed, 1U, GraphicsAllocationState::Writable)
        {
        }

    private:
        void destroy() noexcept override { delete this; }
    };

    FixedBufferAllocator(std::uint8_t* buffer, const std::size_t bytes)
        : m_prebuilt(GraphicsAllocationRef::adoptNew(new FixedAllocation(buffer, bytes)))
        , m_capacity(bytes)
    {
    }

    GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes, const std::size_t) noexcept override
    {
        ++requests;
        lastRequested = bytes;
        if (bytes != m_capacity) return GraphicsFrameError::Capacity;
        return GraphicsAllocationSlice{m_prebuilt, 0U, bytes};
    }

    std::size_t requests = 0U;
    std::size_t lastRequested = 0U;

private:
    GraphicsAllocationRef m_prebuilt;
    std::size_t m_capacity;
};
}

class GraphicsImageWriterTests final : public QObject
{
    Q_OBJECT

private slots:
    void plannedBytesMatchReservation()
    {
        const auto bytes = makeBytes(12U);
        auto source = baseSource(bytes.data(), bytes.size(), 3, 2, 6, GraphicsImagePixelFormat::Mono16);
        const auto plan = planGraphicsImageWrite(source);
        QVERIFY(plan);
        QCOMPARE(plan.value().alignment, std::size_t{2});
        auto allocator = std::make_shared<RefusingAllocator>();
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler builder(context);
        const auto image = writeGraphicsImage(builder, source);
        QVERIFY(!image.isValid());
        QCOMPARE(allocator->lastRequested, plan.value().bytes);
        source.width = 0;
        QCOMPARE(planGraphicsImageWrite(source).error(), GraphicsFrameError::InvalidInput);
        source.width = 3;
        source.pixelFormat = GraphicsImagePixelFormat::Unknown;
        QCOMPARE(planGraphicsImageWrite(source).error(), GraphicsFrameError::InvalidInput);
        source.pixelFormat = GraphicsImagePixelFormat::Mono16;
        source.width = (std::numeric_limits<int>::max)();
        source.height = (std::numeric_limits<int>::max)();
        source.stride = 0;
        QVERIFY(!planGraphicsImageWrite(source));
    }

    void plainCopyMatchesSource()
    {
        const std::vector<std::uint8_t> bytes = makeBytes(8U);
        GraphicsImageWriterSource source =
            baseSource(bytes.data(), bytes.size(), 3, 2, 4, GraphicsImagePixelFormat::Mono8);
        source.sourceFormat = 0x01080001;
        source.frameSequence = 23U;

        GraphicsFrameAssembler builder;
        const GraphicsImage image = writeGraphicsImage(builder, source);
        QVERIFY(image.isValid());
        QCOMPARE(image.pixels.size(), bytes.size());
        QCOMPARE(image.width, 3);
        QCOMPARE(image.height, 2);
        QCOMPARE(image.stride, 4);
        QCOMPARE(image.bitsPerPixel, 8);
        QCOMPARE(image.declaredMonoSourceBits, std::uint8_t{0});
        QCOMPARE(image.sourceFormat, 0x01080001);
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::Mono8);
        QCOMPARE(image.bitAlignment, GraphicsImageBitAlignment::Packed);
        QCOMPARE(image.frameSequence, std::uint64_t{23});
        verifyBytes(image, bytes);
    }

    void plainCopyUsesPackedStrideWhenNoneIsGiven()
    {
        const std::vector<std::uint8_t> bytes = makeBytes(15U);
        const GraphicsImageWriterSource source =
            baseSource(bytes.data(), bytes.size(), 5, 3, 0, GraphicsImagePixelFormat::Mono8);

        GraphicsFrameAssembler builder;
        const GraphicsImage image = writeGraphicsImage(builder, source);
        QCOMPARE(image.stride, 5);
        verifyBytes(image, bytes);
    }

    void refusedStorageDropsPlainCopy()
    {
        const std::vector<std::uint8_t> bytes = makeBytes(12U);
        const GraphicsImageWriterSource source =
            baseSource(bytes.data(), bytes.size(), 4, 3, 4, GraphicsImagePixelFormat::Mono8);
        auto allocator = std::make_shared<RefusingAllocator>();
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler builder(context);

        const GraphicsImage image = writeGraphicsImage(builder, source);
        QCOMPARE(allocator->requests, std::size_t{1});
        QCOMPARE(allocator->lastRequested, bytes.size());
        QVERIFY(!image.isValid());
        QVERIFY(image.data() == nullptr);
        QCOMPARE(image.pixels.size(), std::size_t{0});
    }

    void providedStorageIsUsedWithoutAllocation()
    {
        const std::vector<std::uint8_t> bytes = makeBytes(12U);
        const GraphicsImageWriterSource source =
            baseSource(bytes.data(), bytes.size(), 4, 3, 4, GraphicsImagePixelFormat::Mono8);
        std::vector<std::uint8_t> destination(bytes.size(), 0xAAU);
        auto allocator = std::make_shared<FixedBufferAllocator>(destination.data(), destination.size());
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler builder(context);

        g_allocations.store(0U);
        const GraphicsImage image = writeGraphicsImage(builder, source);
        const std::size_t allocations = g_allocations.load();

        QCOMPARE(allocator->lastRequested, bytes.size());
        QCOMPARE(allocator->requests, std::size_t{1});
        QCOMPARE(allocations, std::size_t{0});
        QVERIFY(image.isValid());
        QCOMPARE(image.data(), destination.data());
        verifyBytes(image, bytes);
    }

    void byteSwapMatchesOneGenReference_data()
    {
        QTest::addColumn<int>("word");
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("height");
        QTest::addColumn<int>("stride");
        QTest::addColumn<int>("size");

        QTest::newRow("mono16-padded-stride") << 2 << 4 << 3 << 10 << 30;
        QTest::newRow("mono16-odd-row") << 2 << 3 << 2 << 7 << 14;
        QTest::newRow("mono16-trailing-bytes") << 2 << 3 << 2 << 7 << 16;
        QTest::newRow("mono32") << 4 << 3 << 2 << 12 << 24;
        QTest::newRow("mono32-trailing-bytes") << 4 << 2 << 2 << 8 << 18;
    }

    void byteSwapMatchesOneGenReference()
    {
        QFETCH(int, word);
        QFETCH(int, width);
        QFETCH(int, height);
        QFETCH(int, stride);
        QFETCH(int, size);

        const std::vector<std::uint8_t> bytes = makeBytes(std::size_t(size));
        const GraphicsImagePixelFormat format = word == 4
            ? GraphicsImagePixelFormat::Mono32
            : GraphicsImagePixelFormat::Mono16;
        GraphicsImageWriterSource source =
            baseSource(bytes.data(), bytes.size(), width, height, stride, format);
        source.operation = GraphicsImageWriterOperation::SwapByteOrder;

        GraphicsFrameAssembler builder;
        const GraphicsImage image = writeGraphicsImage(builder, source);
        QCOMPARE(image.stride, stride);
        QCOMPARE(image.pixelFormat, format);
        verifyBytes(image, swapRows(bytes, height, stride, std::size_t(word)));
    }

    void monoShiftMatchesCameraReference_data()
    {
        QTest::addColumn<int>("declaredBits");
        QTest::addColumn<int>("size");

        QTest::newRow("10-bit") << 10 << 16;
        QTest::newRow("12-bit") << 12 << 16;
        QTest::newRow("15-bit") << 15 << 16;
        QTest::newRow("12-bit-odd-trailing-byte") << 12 << 17;
    }

    void monoShiftMatchesCameraReference()
    {
        QFETCH(int, declaredBits);
        QFETCH(int, size);

        const std::vector<std::uint8_t> bytes = makeBytes(std::size_t(size));
        GraphicsImageWriterSource source =
            baseSource(bytes.data(), bytes.size(), 3, 2, 8, GraphicsImagePixelFormat::Mono16);
        source.operation = GraphicsImageWriterOperation::ShiftMono16;
        source.declaredMonoSourceBits = static_cast<std::uint8_t>(declaredBits);
        source.bitAlignment = GraphicsImageBitAlignment::LeastSignificant;

        std::vector<std::uint8_t> expected = bytes;
        shiftSamples(expected, declaredBits);

        GraphicsFrameAssembler builder;
        const GraphicsImage image = writeGraphicsImage(builder, source);
        QCOMPARE(image.declaredMonoSourceBits, static_cast<std::uint8_t>(declaredBits));
        QCOMPARE(image.bitAlignment, GraphicsImageBitAlignment::LeastSignificant);
        verifyBytes(image, expected);
    }

    void narrowMatchesHeliotisReference()
    {
        const std::vector<std::uint16_t> samples{
            0U, 1U, 255U, 256U, 1024U, 4095U, 65535U, 17U, 300U, 42U, 8U, 9U, 10U, 11U, 12U};
        std::vector<std::uint8_t> bytes(samples.size() * 2U);
        std::memcpy(bytes.data(), samples.data(), bytes.size());
        GraphicsImageWriterSource source =
            baseSource(bytes.data(), bytes.size(), 5, 3, 10, GraphicsImagePixelFormat::Mono16);
        source.operation = GraphicsImageWriterOperation::NarrowMono16To8;
        source.bitsPerPixel = 8;
        source.declaredMonoSourceBits = 0U;

        GraphicsFrameAssembler builder;
        const GraphicsImage image = writeGraphicsImage(builder, source);
        QCOMPARE(image.pixels.size(), std::size_t{15});
        QCOMPARE(image.stride, 5);
        QCOMPARE(image.bitsPerPixel, 8);
        QCOMPARE(image.pixelFormat, GraphicsImagePixelFormat::Mono8);
        verifyBytes(image, narrowSamples(samples, 5, 3));
    }

    void narrowZeroFillsTailSamplesDoNotCover_data()
    {
        QTest::addColumn<int>("sampleCount");
        QTest::newRow("last-row-missing") << 10;
        // The last row starts beyond the end of the source, not at it.
        QTest::newRow("ends-in-first-row") << 4;
    }

    void narrowZeroFillsTailSamplesDoNotCover()
    {
        QFETCH(const int, sampleCount);
        std::vector<std::uint16_t> samples{700U, 12U, 13U, 14U, 15U, 16U, 17U, 18U, 19U, 20U};
        samples.resize(static_cast<std::size_t>(sampleCount));
        std::vector<std::uint8_t> bytes(samples.size() * 2U);
        std::memcpy(bytes.data(), samples.data(), bytes.size());
        GraphicsImageWriterSource source =
            baseSource(bytes.data(), bytes.size(), 5, 3, 10, GraphicsImagePixelFormat::Mono16);
        source.operation = GraphicsImageWriterOperation::NarrowMono16To8;

        GraphicsFrameAssembler builder;
        const GraphicsImage image = writeGraphicsImage(builder, source);
        verifyBytes(image, narrowSamples(samples, 5, 3));
    }

    void narrowHonoursPaddedSourceStride()
    {
        const int width = 3;
        const int height = 2;
        const int sourceStride = 8;
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(sourceStride) * height, 0xEEU);
        const std::uint16_t row0[3] = {10U, 300U, 65535U};
        const std::uint16_t row1[3] = {4U, 5U, 6U};
        std::memcpy(bytes.data(), row0, sizeof(row0));
        std::memcpy(bytes.data() + sourceStride, row1, sizeof(row1));
        GraphicsImageWriterSource source =
            baseSource(bytes.data(), bytes.size(), width, height, sourceStride,
                GraphicsImagePixelFormat::Mono16);
        source.operation = GraphicsImageWriterOperation::NarrowMono16To8;

        GraphicsFrameAssembler builder;
        const GraphicsImage image = writeGraphicsImage(builder, source);
        const std::vector<std::uint8_t> expected{10U, 255U, 255U, 4U, 5U, 6U};
        verifyBytes(image, expected);
    }

    void refusedStorageDropsEveryOperation_data()
    {
        QTest::addColumn<int>("operation");
        QTest::addColumn<int>("format");
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("height");
        QTest::addColumn<int>("stride");
        QTest::addColumn<int>("size");
        QTest::addColumn<int>("declaredBits");

        QTest::newRow("copy")
            << int(GraphicsImageWriterOperation::Copy) << int(GraphicsImagePixelFormat::Mono8)
            << 4 << 3 << 5 << 15 << 0;
        QTest::newRow("swap")
            << int(GraphicsImageWriterOperation::SwapByteOrder)
            << int(GraphicsImagePixelFormat::Mono16) << 3 << 2 << 6 << 12 << 0;
        QTest::newRow("shift")
            << int(GraphicsImageWriterOperation::ShiftMono16)
            << int(GraphicsImagePixelFormat::Mono16) << 3 << 2 << 6 << 12 << 12;
        QTest::newRow("narrow")
            << int(GraphicsImageWriterOperation::NarrowMono16To8)
            << int(GraphicsImagePixelFormat::Mono16) << 3 << 2 << 6 << 12 << 0;
    }

    void refusedStorageDropsEveryOperation()
    {
        QFETCH(int, operation);
        QFETCH(int, format);
        QFETCH(int, width);
        QFETCH(int, height);
        QFETCH(int, stride);
        QFETCH(int, size);
        QFETCH(int, declaredBits);

        const std::vector<std::uint8_t> bytes = makeBytes(std::size_t(size));
        GraphicsImageWriterSource source = baseSource(bytes.data(), bytes.size(), width, height,
            stride, static_cast<GraphicsImagePixelFormat>(format));
        source.operation = static_cast<GraphicsImageWriterOperation>(operation);
        source.declaredMonoSourceBits = static_cast<std::uint8_t>(declaredBits);
        auto allocator = std::make_shared<RefusingAllocator>();
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler builder(context);

        const GraphicsImage image = writeGraphicsImage(builder, source);
        QCOMPARE(allocator->requests, std::size_t{1});
        QVERIFY(!image.isValid());
    }

    void rejectsUnrepresentableInput()
    {
        const std::vector<std::uint8_t> bytes = makeBytes(32U);
        const GraphicsImageWriterSource valid =
            baseSource(bytes.data(), bytes.size(), 4, 2, 4, GraphicsImagePixelFormat::Mono8);
        GraphicsFrameAssembler builder;
        QVERIFY(!writeGraphicsImage(builder, {}).isValid());

        GraphicsImageWriterSource source = valid;
        source.data = nullptr;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = valid;
        source.size = 0U;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = valid;
        source.width = 0;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = valid;
        source.height = 0;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = valid;
        source.pixelFormat = GraphicsImagePixelFormat::Unknown;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = valid;
        source.stride = 3;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = valid;
        source.size = 7U;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = valid;
        source.operation = GraphicsImageWriterOperation::SwapByteOrder;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = baseSource(bytes.data(), bytes.size(), 3, 2, 6, GraphicsImagePixelFormat::Mono16);
        source.operation = GraphicsImageWriterOperation::ShiftMono16;
        source.declaredMonoSourceBits = 0U;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source.declaredMonoSourceBits = 16U;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = baseSource(bytes.data(), bytes.size(), 3, 2, 4, GraphicsImagePixelFormat::Mono8);
        source.operation = GraphicsImageWriterOperation::NarrowMono16To8;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = baseSource(bytes.data(), bytes.size(), 3, 2, 6, GraphicsImagePixelFormat::Mono16);
        source.operation = GraphicsImageWriterOperation::NarrowMono16To8;
        source.size = 13U;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());

        source = baseSource(bytes.data(), bytes.size(), 3, 2, 5, GraphicsImagePixelFormat::Mono16);
        source.operation = GraphicsImageWriterOperation::NarrowMono16To8;
        QVERIFY(!writeGraphicsImage(builder, source).isValid());
    }

    void invalidLayoutDoesNotRequestDestination()
    {
        const auto bytes = makeBytes(6U);
        const auto source = baseSource(bytes.data(), bytes.size(), 3, 1, 6,
            GraphicsImagePixelFormat::YCbCr422_8);
        auto allocator = std::make_shared<RefusingAllocator>();
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler builder(context);
        GraphicsImageFailure failure = GraphicsImageFailure::None;
        QVERIFY(!writeGraphicsImageWithFailure(builder, source, &failure).isValid());
        QCOMPARE(failure, GraphicsImageFailure::OddWidth);
        QCOMPARE(allocator->requests, std::size_t{0});
    }

    void reportsTheFailedMono16Rule()
    {
        constexpr int width = 4;
        constexpr int height = 2;
        constexpr int minimumStride = width * 2;
        const auto bytes = makeBytes(minimumStride * height);
        const auto valid = baseSource(bytes.data(), bytes.size(), width, height,
            minimumStride, GraphicsImagePixelFormat::Mono16);
        auto allocator = std::make_shared<RefusingAllocator>();
        GraphicsFrameContext context(allocator);
        GraphicsFrameAssembler refusingBuilder(context);
        const auto check = [&](const GraphicsImageWriterSource& source,
                               GraphicsImageFailure expected) {
            GraphicsImageFailure failure = GraphicsImageFailure::None;
            QVERIFY(!writeGraphicsImageWithFailure(refusingBuilder, source, &failure).isValid());
            QCOMPARE(failure, expected);
            QCOMPARE(GraphicsImageValidation::layoutFailure(
                source.pixelFormat, source.width, source.height, source.stride, source.size),
                expected == GraphicsImageFailure::StorageRefused
                    ? GraphicsImageFailure::None : expected);
        };

        auto source = valid;
        source.width = 0;
        check(source, GraphicsImageFailure::InvalidDimensions);
        source = valid;
        --source.stride;
        check(source, GraphicsImageFailure::StrideBelowMinimum);
        source = valid;
        --source.size;
        check(source, GraphicsImageFailure::TruncatedBytes);
        QCOMPARE(allocator->requests, std::size_t{0});

        check(valid, GraphicsImageFailure::StorageRefused);
        QCOMPARE(allocator->requests, std::size_t{1});

        GraphicsFrameAssembler builder;
        GraphicsImageFailure failure = GraphicsImageFailure::StorageRefused;
        const auto image = writeGraphicsImageWithFailure(builder, valid, &failure);
        QVERIFY(image.isValid());
        QCOMPARE(failure, GraphicsImageFailure::None);
        QCOMPARE(image.stride, minimumStride);
        QCOMPARE(image.pixels.size(), bytes.size());
        QVERIFY(std::memcmp(image.data(), bytes.data(), bytes.size()) == 0);
    }
};

QTEST_APPLESS_MAIN(GraphicsImageWriterTests)

#include "GraphicsImageWriterTests.moc"
