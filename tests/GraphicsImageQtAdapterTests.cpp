#include "engine/GraphicsImageQtAdapter.h"

#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsImageScalar.h"

#include <QImage>
#include <QRgbaFloat>
#include <QTest>
#include <limits>
#include <memory>
#include <new>

namespace
{
class ManagedTestAllocator final : public GraphicsFrameAllocator,
                                   public std::enable_shared_from_this<ManagedTestAllocator>
{
public:
    explicit ManagedTestAllocator(const std::size_t budgetBytes, const std::uint64_t domain = 101U)
        : m_budgetBytes(budgetBytes), m_domainId(domain)
    {
    }

    [[nodiscard]] bool isManaged() const noexcept override { return true; }
    [[nodiscard]] std::uint64_t domainId() const noexcept override { return m_domainId; }

    void setFailAllocation(const bool enabled) noexcept { m_failAllocation = enabled; }
    void disconnect() noexcept { m_disconnected = true; }

    [[nodiscard]] std::size_t writableBytes() const noexcept { return m_writableBytes; }
    [[nodiscard]] std::size_t publishedBytes() const noexcept { return m_publishedBytes; }
    [[nodiscard]] std::size_t managedBytes() const noexcept { return m_writableBytes + m_publishedBytes; }

    GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes,
                                                     const std::size_t alignment) noexcept override
    {
        if (m_disconnected) return GraphicsFrameError::Disconnected;
        if (bytes == 0U || alignment == 0U || (alignment & (alignment - 1U)) != 0U)
            return GraphicsFrameError::InvalidInput;
        if (m_failAllocation) return GraphicsFrameError::Allocation;
        if (bytes > m_budgetBytes || managedBytes() > m_budgetBytes - bytes)
            return GraphicsFrameError::Capacity;
        auto* alloc = TestManagedAllocation::create(weak_from_this(), m_domainId, bytes, alignment);
        if (!alloc) return GraphicsFrameError::Allocation;
        m_writableBytes += bytes;
        return GraphicsAllocationSlice{GraphicsAllocationRef::adoptNew(alloc), 0U, bytes};
    }

private:
    class TestManagedAllocation final : public GraphicsAllocation
    {
    public:
        static TestManagedAllocation* create(std::weak_ptr<ManagedTestAllocator> owner,
                                             const std::uint64_t domain,
                                             const std::size_t bytes,
                                             std::size_t alignment) noexcept
        {
            if (alignment < alignof(TestManagedAllocation)) alignment = alignof(TestManagedAllocation);
            const std::size_t header = graphics_frame_detail::roundUp(sizeof(TestManagedAllocation), alignment);
            if (bytes > (std::numeric_limits<std::size_t>::max)() - header) return nullptr;
            void* raw = ::operator new(header + bytes, std::align_val_t(alignment), std::nothrow);
            if (!raw) return nullptr;
            auto* data = static_cast<std::byte*>(raw) + header;
            return ::new (raw) TestManagedAllocation(std::move(owner), domain, data, bytes, alignment);
        }

    private:
        TestManagedAllocation(std::weak_ptr<ManagedTestAllocator> owner, const std::uint64_t domain,
                              std::byte* data, const std::size_t bytes, const std::size_t alignment) noexcept
            : GraphicsAllocation(data, bytes, GraphicsAllocationOrigin::Managed, 1U,
                                 GraphicsAllocationState::Writable, domain)
            , m_owner(std::move(owner)), m_alignment(alignment)
        {
        }
        void onPublish() noexcept override
        {
            if (auto owner = m_owner.lock())
            {
                owner->m_writableBytes -= capacity();
                owner->m_publishedBytes += capacity();
                m_published = true;
            }
        }
        void destroy() noexcept override
        {
            if (auto owner = m_owner.lock())
            {
                if (m_published) owner->m_publishedBytes -= capacity();
                else owner->m_writableBytes -= capacity();
            }
            const std::size_t alignment = m_alignment;
            this->~TestManagedAllocation();
            ::operator delete(static_cast<void*>(this), std::align_val_t(alignment));
        }

        std::weak_ptr<ManagedTestAllocator> m_owner;
        std::size_t m_alignment;
        bool m_published = false;
    };

    std::size_t m_budgetBytes = 0;
    std::uint64_t m_domainId = 0;
    bool m_failAllocation = false;
    bool m_disconnected = false;
    std::size_t m_writableBytes = 0;
    std::size_t m_publishedBytes = 0;
};
} // namespace

class GraphicsImageQtAdapterTests final : public QObject
{
    Q_OBJECT

private slots:
    void preservesScalarFloatQImageAndRejectsFloatColor()
    {
        QImage source(3, 1, QImage::Format_RGBX32FPx4);
        auto* row = reinterpret_cast<QRgbaFloat32*>(source.scanLine(0));
        row[0] = QRgbaFloat32{-10, -10, -10, 1};
        row[1] = QRgbaFloat32{1e30F, 1e30F, 1e30F, 1};
        const float nan = std::numeric_limits<float>::quiet_NaN();
        row[2] = QRgbaFloat32{nan, nan, nan, 1};

        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        const auto image = graphicsImageFromQImage(builder, source);
        QVERIFY(image.hasValue());
        QCOMPARE(image.value().pixelFormat, GraphicsImagePixelFormat::Mono32Float);
        QCOMPARE(graphicsImageScalarAt(image.value(), 0, 0), -10.0);
        QCOMPARE(graphicsImageScalarAt(image.value(), 1, 0), static_cast<double>(1e30F));
        QVERIFY(std::isnan(graphicsImageScalarAt(image.value(), 2, 0)));

        row[0] = QRgbaFloat32{1, 2, 3, 1};
        const auto invalid = graphicsImageFromQImage(builder, source);
        QVERIFY(!invalid.hasValue());
        QCOMPARE(invalid.error(), GraphicsFrameError::InvalidInput);
        QCOMPARE(builder.openWriteRegions(), std::size_t(0));
    }

    void preservesMono16AndPadding()
    {
        QImage source(3, 2, QImage::Format_Grayscale16);
        source.fill(0x1234);
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        const auto image = graphicsImageFromQImage(builder, source);
        QVERIFY(image.hasValue());
        QCOMPARE(image.value().pixelFormat, GraphicsImagePixelFormat::Mono16);
        QCOMPARE(image.value().bitsPerPixel, 16);
        QCOMPARE(image.value().stride, source.bytesPerLine());
        QCOMPARE(image.value().pixels.size(),
                 static_cast<std::size_t>(source.bytesPerLine() * source.height()));
    }

    void preservesRgbFormatsAndDirectBgraSwizzle()
    {
        GraphicsFrameAssembler builder(GraphicsFrameContext::local());
        QImage rgb(2, 1, QImage::Format_RGB888);
        const auto rgbRes = graphicsImageFromQImage(builder, rgb);
        QVERIFY(rgbRes.hasValue());
        QCOMPARE(rgbRes.value().pixelFormat, GraphicsImagePixelFormat::RGB24);

        QImage rgba(2, 1, QImage::Format_RGBA8888);
        const auto rgbaRes = graphicsImageFromQImage(builder, rgba);
        QVERIFY(rgbaRes.hasValue());
        QCOMPARE(rgbaRes.value().pixelFormat, GraphicsImagePixelFormat::RGBA32);

        QImage argb(2, 1, QImage::Format_ARGB32);
        argb.setPixelColor(0, 0, QColor(10, 20, 30, 40));
        argb.setPixelColor(1, 0, QColor(200, 150, 100, 255));
        const auto argbRes = graphicsImageFromQImage(builder, argb);
        QVERIFY(argbRes.hasValue());
        QCOMPARE(argbRes.value().pixelFormat, GraphicsImagePixelFormat::RGBA32);
        QCOMPARE(argbRes.value().data()[0], std::uint8_t(10));
        QCOMPARE(argbRes.value().data()[1], std::uint8_t(20));
        QCOMPARE(argbRes.value().data()[2], std::uint8_t(30));
        QCOMPARE(argbRes.value().data()[3], std::uint8_t(40));
    }

    void managedContextCapacityAllocationAndDisconnectedErrors()
    {
        QImage source(8, 8, QImage::Format_RGBA8888);
        source.fill(QColor(12, 34, 56, 78));

        {
            auto allocator = std::make_shared<ManagedTestAllocator>(512U);
            GraphicsFrameContext context(allocator);

            {
                GraphicsFrameAssembler builder(context);
                auto imageRes = graphicsImageFromQImage(builder, source);
                QVERIFY(imageRes.hasValue());
                QCOMPARE(imageRes.value().pixels.allocation()->origin(), GraphicsAllocationOrigin::Managed);
                QCOMPARE(imageRes.value().pixels.allocation()->domainId(), std::uint64_t(101));
                builder.addImage("image", std::move(imageRes).value(), "Image");
                auto frame = std::move(builder).publish();
                QVERIFY(frame.hasValue());
                QCOMPARE(allocator->publishedBytes(), std::size_t(256));
            }
            QCOMPARE(allocator->publishedBytes(), std::size_t(0));
            QCOMPARE(allocator->writableBytes(), std::size_t(0));

            QImage oversized(32, 32, QImage::Format_RGBA8888);
            oversized.fill(Qt::red);
            {
                GraphicsFrameAssembler builder(context);
                const auto over = graphicsImageFromQImage(builder, oversized);
                QVERIFY(!over.hasValue());
                QCOMPARE(over.error(), GraphicsFrameError::Capacity);
                QCOMPARE(builder.openWriteRegions(), std::size_t(0));
            }
            QCOMPARE(allocator->managedBytes(), std::size_t(0));

            allocator->setFailAllocation(true);
            {
                GraphicsFrameAssembler builder(context);
                const auto allocFail = graphicsImageFromQImage(builder, source);
                QVERIFY(!allocFail.hasValue());
                QCOMPARE(allocFail.error(), GraphicsFrameError::Allocation);
            }
            allocator->setFailAllocation(false);

            allocator->disconnect();
            GraphicsFrameAssembler shutBuilder(context);
            const auto shut = graphicsImageFromQImage(shutBuilder, source);
            QVERIFY(!shut.hasValue());
            QCOMPARE(shut.error(), GraphicsFrameError::Disconnected);
        }

        {
            GraphicsFrameContext disconnected(nullptr);
            GraphicsFrameAssembler builder(disconnected);
            const auto res = graphicsImageFromQImage(builder, source);
            QVERIFY(!res.hasValue());
            QCOMPARE(res.error(), GraphicsFrameError::Disconnected);
        }
    }
};

QTEST_MAIN(GraphicsImageQtAdapterTests)
#include "GraphicsImageQtAdapterTests.moc"
