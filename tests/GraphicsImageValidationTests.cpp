#include "GraphicsImageFixture.h"
#include "engine/GraphicsFrameInternals.h"
#include "data/GraphicsImageReader.h"

#include <QtTest/QtTest>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace
{
struct BuiltImage
{
    std::vector<std::uint8_t> bytes;
    GraphicsResult<GraphicsFrame> frame = GraphicsFrameError::InvalidInput;
};

BuiltImage makeImage(
    const GraphicsPixelFormat format,
    const int width,
    const int height,
    const int stride,
    const std::size_t size)
{
    BuiltImage result;
    result.bytes.resize(size, 0U);
    GraphicsFrameBuilder builder;
    (void)builder.addImage("image", GraphicsImageSource{
        result.bytes.empty() ? nullptr : result.bytes.data(), width, height, format, stride, size});
    result.frame = builder.publish();
    return result;
}

int storedBitsPerPixel(const graphics_channel_table::Format& format)
{
    int bits = 0;
    for (const char sample : format.samples)
        if (sample != '|') bits += format.step != 0U ? format.step : graphics_channel_table::sampleBits(format, sample);
    return bits / format.columns;
}
}

class GraphicsImageValidationTests final : public QObject
{
    Q_OBJECT

private slots:
    void acceptsPaddedMono8()
    {
        auto built = makeImage(GraphicsPixelFormat::Mono8, 3, 2, 4, 8);
        QVERIFY(built.frame.hasValue());
        QVERIFY(built.frame.value().isValid());
    }

    // Old rejectsUndersizedStorage expected rejection: missing samples at the end of the bytes are invalid
    // samples in an allowed image now.
    void allowsMissingSamplesAtEnd()
    {
        auto built = makeImage(GraphicsPixelFormat::Mono8, 4, 2, 4, 7);
        QVERIFY(built.frame.hasValue());
        const GraphicsFrame& frame = built.frame.value();
        QVERIFY(frame.isValid());
        const GraphicsImageReader reader(imageHandle(frame));
        QVERIFY(reader.isValid());
        QCOMPARE(reader.stored(0, 0, 0), 0.0);
        QVERIFY(std::isnan(reader.stored(0, 3, 1)));
    }

    void rejectsShortFormatRow()
    {
        auto built = makeImage(GraphicsPixelFormat::RGB8, 4, 1, 11, 11);
        QVERIFY(!built.frame.hasValue());
        QCOMPARE(built.frame.error(), GraphicsFrameError::InvalidInput);
    }

    void rejectsOddYcbcrWidth()
    {
        auto built = makeImage(GraphicsPixelFormat::YCbCr422_8, 3, 1, 6, 6);
        QVERIFY(!built.frame.hasValue());
        QCOMPARE(built.frame.error(), GraphicsFrameError::InvalidInput);
    }

    void rejectsShortPackedRow()
    {
        auto built = makeImage(GraphicsPixelFormat::Mono10p, 5, 1, 6, 6);
        QVERIFY(!built.frame.hasValue());
        QCOMPARE(built.frame.error(), GraphicsFrameError::InvalidInput);
    }

    void acceptsWordAlignedPackedRow()
    {
        auto built = makeImage(GraphicsPixelFormat::Mono10p, 5, 1, 10, 10);
        QVERIFY(built.frame.hasValue());
        QVERIFY(built.frame.value().isValid());
    }

    void acceptsJpegPayloadWithoutRows()
    {
        const std::vector<std::uint8_t> bytes(128U, 0U);
        GraphicsFrameBuilder builder;
        GraphicsSampleComponentLayout layout;
        layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTLPayloadType, 5U, std::nullopt, {}};
        layout.extent = GraphicsSampleExtent{640U, 480U};
        layout.parts.resize(1U);
        layout.parts.front().kind = GraphicsSampleStorageKind::Encoded;
        const auto source = builder.addSourceComponent("original", layout, {{bytes.data(), bytes.size()}});
        builder.addImage("image", source);
        const auto frame = builder.publish();
        QVERIFY(frame.hasValue());
        const GraphicsImage& image = frame.value().images().front().payload;
        QCOMPARE(image.width, 640);
        QCOMPARE(image.height, 480);
        const GraphicsImageReader reader(imageHandle(frame.value()));
        QVERIFY(reader.isValid());
        QCOMPARE(reader.info.family, GraphicsImagePixelFamily::Jpeg);
        QCOMPARE(QString::fromUtf8(reader.name().data(), static_cast<int>(reader.name().size())),
                 QStringLiteral("JPEG"));
        QCOMPARE(reader.channelCount(), std::size_t{0U});
    }

    void rejectsUnknownFormat()
    {
        auto built = makeImage(GraphicsPixelFormat::Unknown, 1, 1, 1, 1);
        QVERIFY(!built.frame.hasValue());
        QCOMPARE(built.frame.error(), GraphicsFrameError::InvalidInput);
    }

    // GE-48: one standard format table serves validation, decoding, tiling, hover, and
    // analysis. Pin the official names and the layout of every described format.
    void formatTableDescribesEveryFormat()
    {
        using namespace graphics_channel_table;
        QSet<QString> names;
        const GraphicsRegisteredFormat* entries = GraphicsFormatRegistry::begin();
        for (std::size_t index = 0U; index < GraphicsFormatRegistry::count(); ++index)
        {
            const GraphicsRegisteredFormat& entry = entries[index];
            const QString name = QString::fromLatin1(entry.name.data(), static_cast<int>(entry.name.size()));
            QVERIFY2(!names.contains(name), entry.name.data());
            names.insert(name);
            QCOMPARE(GraphicsFormatRegistry::find(entry.identity()), &entry);
            if (const Format* const format = find(entry))
            {
                QVERIFY(format->columns >= 1U && format->columns <= 4U);
                QVERIFY(format->chromaRows >= 1U && format->chromaRows <= 2U);
                QVERIFY(!format->samples.empty());
                QVERIFY(channelCount(*format) >= 1U);
                QVERIFY(planeCount(*format) >= 1U);
                if (format->packing == Packing::Bytes)
                {
                    QCOMPARE(format->step, std::uint8_t{8U});
                    QVERIFY(format->bits <= format->step);
                }
                else if (format->packing == Packing::Words)
                {
                    QVERIFY(format->step == 16U || format->step == 32U || format->step == 64U);
                    QVERIFY(format->bits <= format->step);
                }
                else if (format->packing == Packing::Bits)
                {
                    QVERIFY(format->step == 0U || format->step == format->bits);
                    if (format->step == 0U)
                        QVERIFY(format->samples == "RGB" || format->samples == "BGR");
                }
                else // GigePairs: two samples of 10 or 12 bits in three bytes, single component only
                {
                    QCOMPARE(format->step, std::uint8_t{12U});
                    QVERIFY(format->bits == 10U || format->bits == 12U);
                    QCOMPARE(format->samples.size(), std::size_t{1U});
                    QVERIFY(format->samples[0] == 'M' || format->samples[0] == 'F');
                }
            }
        }
        QCOMPARE(GraphicsFormatRegistry::count(), std::size_t{288U});

        // Every official image/coordinate/confidence/data format except the two packed colour
        // formats and the six deprecated mono colour formats has a channel description.
        int undescribed = 0;
        for (const GraphicsRegisteredFormat* entry = GraphicsFormatRegistry::begin();
             entry != GraphicsFormatRegistry::end(); ++entry)
        {
            if (find(*entry) != nullptr) continue;
            ++undescribed;
            QVERIFY(entry->code == 0x0220001CU || entry->code == 0x02240034U || entry->kind == GraphicsRegisteredFormatKind::Deprecated);
        }
        QCOMPARE(undescribed, 8);

        const auto format = [](const GraphicsPixelFormat value) {
            const auto* const registered = graphics_frame_detail::registeredFormat(value);
            Q_ASSERT(registered != nullptr);
            const auto* const described = find(*registered);
            Q_ASSERT(described != nullptr);
            return *described;
        };
        const auto packed = [&format](const GraphicsPixelFormat value) {
            return storedBitsPerPixel(format(value));
        };
        QCOMPARE(packed(GraphicsPixelFormat::Mono1p), 1);
        QCOMPARE(packed(GraphicsPixelFormat::YCbCr422_8), 16);
        QCOMPARE(packed(GraphicsPixelFormat::RGB10p), 30);
        QCOMPARE(packed(GraphicsPixelFormat::RGB8a32), 32);
        QCOMPARE(packed(GraphicsPixelFormat::BGR8a32), 32);
        QCOMPARE(packed(GraphicsPixelFormat::BayerBG14p), 14);
        // A BiColor pixel has green, and red or blue (PFNC BiColorRGBG8: 16 bits per pixel).
        QCOMPARE(packed(GraphicsPixelFormat::BiColorRGBG8), 16);
        QCOMPARE(packed(GraphicsPixelFormat::BiColorRGBG10p), 20);
        QCOMPARE(QString::fromLatin1(
                     GraphicsFormatRegistry::find(GraphicsFormatAuthority::Pfnc, 0x02100043U)->name.data()),
                 QStringLiteral("YCbCr422_8_CbYCrY"));

        // The format name itself fixes how many bits a sample occupies; the old Packing
        // argument is gone.
        QCOMPARE(format(GraphicsPixelFormat::Mono10p).step, std::uint8_t{10U});
        QCOMPARE(format(GraphicsPixelFormat::Mono10Packed).step, std::uint8_t{12U});
        QCOMPARE(format(GraphicsPixelFormat::BayerRG12).step, std::uint8_t{16U});
        QCOMPARE(format(GraphicsPixelFormat::RGB12).step, std::uint8_t{16U});
        QCOMPARE(storedBitsPerPixel(format(GraphicsPixelFormat::RGB12)), 48);
        QCOMPARE(format(GraphicsPixelFormat::Mono16).step, std::uint8_t{16U});
        QCOMPARE(format(GraphicsPixelFormat::Mono8).step, std::uint8_t{8U});
        QCOMPARE(format(GraphicsPixelFormat::Mono14p).step, std::uint8_t{14U});
        QCOMPARE(format(GraphicsPixelFormat::RGB10p).step, std::uint8_t{10U});
        QCOMPARE(storedBitsPerPixel(format(GraphicsPixelFormat::BiColorRGBG12)), 32);
        QVERIFY(format(GraphicsPixelFormat::Mono12p).packing == Packing::Bits);
        QVERIFY(format(GraphicsPixelFormat::Mono12Packed).packing == Packing::GigePairs);

        // High-bit words have no standard name; an explicit sample arrangement keeps them.
        ImageSamples highBits{1, 1, GraphicsPixelFormat::Unknown, bytesOf<std::uint16_t>({0xABC0U, 0x1230U, 0x4560U}), 0, 12};
        highBits.arrangement = SampleArrangement{{GraphicsChannelRole::Red, GraphicsChannelRole::Green, GraphicsChannelRole::Blue},
                                                 12U, 16U, true};
        const auto highImage = publishedImage(highBits);
        QVERIFY(highImage);
        const GraphicsImageReader highReader(highImage);
        QVERIFY(highReader.isValid());
        QCOMPARE(highReader.packing, ImageSampleOrder::HighBits);
        QCOMPARE(highReader.info.componentBits, 12);
        QCOMPARE(highReader.storedBits, 48);

        graphics_frame_detail::StandardImagePlan plan;
        QVERIFY(planStandardImage(GraphicsPixelFormat::Mono12p, 5, 1, 0, plan) == nullptr);
        QCOMPARE(plan.rowBytes, std::size_t{8U});
        QVERIFY(planStandardImage(GraphicsPixelFormat::Mono10Packed, 5, 1, 0, plan) == nullptr);
        QCOMPARE(plan.rowBytes, std::size_t{8U});
        QVERIFY(planStandardImage(GraphicsPixelFormat::BayerRG10, 5, 1, 0, plan) == nullptr);
        QCOMPARE(plan.rowBytes, std::size_t{10U});
        QVERIFY(planStandardImage(GraphicsPixelFormat::BayerRG12, 8, 2, 12, plan) != nullptr);
        QVERIFY(planStandardImage(GraphicsPixelFormat::Mono8, 8, 2, 16, plan) == nullptr);
        QCOMPARE(plan.rowBytes, std::size_t{8U});
        QVERIFY(planStandardImage(GraphicsPixelFormat::Mono8, 8, 2, 7, plan) != nullptr);
        // 4:2:2 groups span two pixels, so the width must be even.
        QVERIFY(planStandardImage(GraphicsPixelFormat::YCbCr422_8, 3, 1, 6, plan) != nullptr);
        QVERIFY(planStandardImage(GraphicsPixelFormat::YCbCr422_8, 4, 1, 8, plan) == nullptr);

        QVERIFY(format(GraphicsPixelFormat::YCbCr422_8_CbYCrY).samples.front() == 'U');
        QVERIFY(format(GraphicsPixelFormat::BGRa16).samples.find("BGR") == 0U);
        QVERIFY(format(GraphicsPixelFormat::RGBa16).samples.find("RGB") == 0U && format(GraphicsPixelFormat::RGBa16).samples.back() == 'T');
        QVERIFY(format(GraphicsPixelFormat::RGB8a32).samples.find('x') != std::string_view::npos);
        QVERIFY(format(GraphicsPixelFormat::RGB8a32).samples.find('T') == std::string_view::npos);
        QCOMPARE(channelCount(format(GraphicsPixelFormat::RGB8a32)), std::size_t{3U});
        QCOMPARE(format(GraphicsPixelFormat::BiColorBGRG10).samples, std::string_view("BGRG"));
        QCOMPARE(format(GraphicsPixelFormat::BiColorRGBG10).samples, std::string_view("RGBG"));
        // Out-of-range values describe no format instead of reading past the table.
        QCOMPARE(graphics_frame_detail::registeredFormat(static_cast<GraphicsPixelFormat>(250U)), nullptr);
    }
};

QTEST_APPLESS_MAIN(GraphicsImageValidationTests)

#include "GraphicsImageValidationTests.moc"
