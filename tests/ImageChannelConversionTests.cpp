#include "GraphicsImageFixture.h"
#include "GraphicsStandardRgbPlanarSourceFixture.h"
#include "GraphicsStandardYcbcr420SourceFixture.h"
#include "engine/backends/ImageChannelConversion.h"
#include "engine/backends/NativeImageConversion.h"

#include <QtTest/QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace
{
using Format = GraphicsPixelFormat;
using Role = GraphicsChannelRole;
using Codes = std::vector<double>;
using NativeImageConversion::displayableImage;

/** An image of all channels of a component with the parts @p raw. */
template <typename Parts>
GraphicsImageHandle imageOfParts(const GraphicsSampleComponentLayout& layout, const Parts& raw)
{
    std::vector<GraphicsSamplePartSource> parts;
    for (const auto& bytes : raw) parts.push_back({bytes.data(), bytes.size()});
    GraphicsFrameBuilder builder;
    builder.addImage("image", builder.addSourceComponent("original", layout, parts.data(), parts.size()));
    const auto frame = builder.publish();
    return frame ? imageHandle(frame.value()) : GraphicsImageHandle();
}

GraphicsImageHandle arranged(const int width, const int height, std::vector<std::uint8_t> bytes, SampleArrangement arrangement)
{
    ImageSamples image{width, height, Format::Unknown, std::move(bytes)};
    image.arrangement = std::move(arrangement);
    return publishedImage(image);
}

void compareCopy(const GraphicsImageHandle& image, const Format format, const Codes& codes, const int significantBits = 0)
{
    QVERIFY(image);
    const auto shown = displayableImage(image);
    QVERIFY(shown);
    QVERIFY(shown.frame().sourceComponents().data() != image.frame().sourceComponents().data());
    QCOMPARE(quint32(imageFormat(shown)), quint32(format));
    QCOMPARE(imageCodes(shown), codes);
    QCOMPARE(int(shown->significantBits), significantBits);
    // The display loops read the copy directly.
    const GraphicsImageReader reader(shown);
    QVERIFY(reader.isValid() && reader.data() != nullptr);
}
} // namespace

class ImageChannelConversionTests final : public QObject
{
    Q_OBJECT

private slots:
    void ordinaryImagesAreNotCopied()
    {
        for (const auto& image : {
                 ImageSamples{4, 1, Format::Mono8, {1, 2, 3, 4}}, ImageSamples{4, 1, Format::Mono12p, {1, 2, 3, 4, 5, 6}},
                 ImageSamples{2, 1, Format::Mono12Packed, {1, 2, 3}}, ImageSamples{2, 1, Format::BGR8, {1, 2, 3, 4, 5, 6}},
                 ImageSamples{2, 1, Format::RGB8a32, {1, 2, 3, 0, 4, 5, 6, 0}},
                 ImageSamples{2, 1, Format::YCbCr422_8, {1, 2, 3, 4}}, ImageSamples{2, 2, Format::BayerRG8, {1, 2, 3, 4}},
                 ImageSamples{1, 1, Format::Mono32f, bytesOf({1.5F})}, ImageSamples{1, 1, Format::Data64f, bytesOf({1.5})}})
        {
            const auto handle = publishedImage(image);
            QVERIFY(handle);
            const auto shown = displayableImage(handle);
            QCOMPARE(imageBytes(shown).data(), imageBytes(handle).data());
        }
    }

    void numbersKeepTheirValue()
    {
        compareCopy(publishedImage({4, 1, Format::Mono4p, {0x21, 0xF3}}), Format::Mono16, {1, 2, 3, 15}, 4);
        compareCopy(publishedImage({3, 1, Format::Mono8s, {0x80, 0xFF, 0x7F}}), Format::Data32s, {-128, -1, 127});
        compareCopy(publishedImage({2, 1, Format::Data16s, bytesOf<std::int16_t>({-32768, 77})}), Format::Data32s, {-32768, 77});
        compareCopy(publishedImage({3, 1, Format::Confidence1, {0, 1, 1}}), Format::Mono1p, {0, 1, 1});
        // Big-endian words with a padding that shifts the second row by an odd number of bytes.
        ImageSamples words{2, 2, Format::Mono12, {0x01, 0x23, 0x0A, 0xBC, 0xEE, 0x0F, 0xFF, 0x00, 0x01}, 5};
        GraphicsFrameBuilder builder;
        GraphicsImageSource source{words.bytes.data(), 2, 2, Format::Mono12, 5, words.bytes.size()};
        source.byteOrder = GraphicsSampleByteOrder::BigEndian;
        builder.addImage("image", source);
        const auto frame = builder.publish();
        QVERIFY(frame);
        compareCopy(imageHandle(frame.value()), Format::Mono16, {0x123, 0xABC, 0xFFF, 0x001}, 12);
        // Two numbers that are the same as float.
        const std::vector<double> close{16777216.0, 16777217.0};
        auto swapped = bytesOf(close);
        for (std::size_t i = 0U; i < swapped.size(); i += sizeof(double))
            std::reverse(swapped.begin() + static_cast<std::ptrdiff_t>(i), swapped.begin() + static_cast<std::ptrdiff_t>(i + sizeof(double)));
        GraphicsFrameBuilder doubles;
        GraphicsImageSource big{swapped.data(), 2, 1, Format::Data64f, 0, swapped.size()};
        big.byteOrder = GraphicsSampleByteOrder::BigEndian;
        doubles.addImage("image", big);
        const auto doubleFrame = doubles.publish();
        QVERIFY(doubleFrame);
        compareCopy(imageHandle(doubleFrame.value()), Format::Data64f, close);
    }

    void missingNumbersAreZeroOrInvalid()
    {
        // The last sample did not arrive.
        compareCopy(publishedImage({3, 1, Format::Mono16, {5, 0, 6, 0}}), Format::Mono16, {5, 6, 0}, 16);
        auto bytes = bytesOf({1.0F, 2.0F, 3.0F});
        bytes.resize(8U);
        const auto shown = displayableImage(publishedImage({3, 1, Format::Mono32f, bytes}));
        QVERIFY(shown);
        const auto codes = imageCodes(shown);
        QVERIFY(codes[0] == 1.0 && codes[1] == 2.0 && std::isnan(codes[2]));
        auto doubles = bytesOf({16777217.0, 2.0});
        doubles.resize(8U);
        const auto wide = displayableImage(publishedImage({2, 1, Format::Data64f, doubles}));
        QVERIFY(wide);
        QCOMPARE(quint32(imageFormat(wide)), quint32(Format::Data64f));
        QVERIFY(imageCodes(wide)[0] == 16777217.0 && std::isnan(imageCodes(wide)[1]));
    }

    void filterSamplesKeepTheirFilter()
    {
        compareCopy(publishedImage({2, 2, Format::BayerGB4p, {0xF0, 0x81}}), Format::BayerGB8, {0, 255, 17, 136});
        const GraphicsMosaicPattern pattern{2U, 2U, {Role::Blue, Role::Green, Role::Green, Role::Red}};
        SampleArrangement high{{Role::Mosaic}, 12U, 16U, false, GraphicsSampleType::Unsigned, pattern};
        // Samples from a high bit on are ordinary; a depth without a loop moves to the high bits of a word.
        high.bits = 11U;
        compareCopy(arranged(2, 2, bytesOf<std::uint16_t>({1, 2, 1024, 2047}), high), Format::BayerBG16, {32, 64, 32768, 65504});
    }

    void planesBecomeOrdinaryColors()
    {
        using namespace GraphicsStandardRgbPlanarSourceFixture;
        Codes expected;
        for (const auto& row : colors)
            for (const auto& pixel : row) expected.insert(expected.end(), std::begin(pixel), std::end(pixel));
        compareCopy(imageOfParts(layout(), bytes()), Format::RGB8, expected);
        for (const auto& spec : wordCases)
            for (const auto order : {GraphicsSampleByteOrder::LittleEndian, GraphicsSampleByteOrder::BigEndian})
                compareCopy(imageOfParts(wordLayout(spec, order), wordBytes(spec, false, order)), Format::RGB8, expected);
    }

    void channelsAreFoundByWhatTheyAre()
    {
        // Blue, alpha, red and green, in this order.
        const auto image = arranged(2, 1, {1, 2, 3, 4, 5, 6, 7, 8}, {{Role::Blue, Role::Alpha, Role::Red, Role::Green}});
        compareCopy(image, Format::RGBa8, {3, 4, 1, 2, 7, 8, 5, 6});
    }

    void sharedChromaBecomesColors()
    {
        using namespace GraphicsStandardYcbcr420SourceFixture;
        Codes expected;
        for (const auto& row : rgb)
            for (const auto& pixel : row) expected.insert(expected.end(), pixel.begin(), pixel.end());
        const std::array<int, 2> strides{6, 8};
        compareCopy(imageOfParts(layout(strides), bytes(strides)), Format::RGB8, expected);
    }

    void limitedRangeAndMatrixComeFromTheFormatOrTheProducer()
    {
        // Reference values of BT.601 and BT.709 with codes from 16 to 235: white, black, and full red.
        const std::vector<std::uint8_t> white{235, 128, 235, 128}, black{16, 128, 16, 128};
        for (const Format format : {Format::YCbCr601_422_8, Format::YCbCr709_422_8})
        {
            compareCopy(publishedImage({2, 1, format, white}), Format::RGB8, {255, 255, 255, 255, 255, 255});
            compareCopy(publishedImage({2, 1, format, black}), Format::RGB8, {0, 0, 0, 0, 0, 0});
        }
        compareCopy(publishedImage({2, 1, Format::YCbCr601_422_8, {81, 90, 81, 240}}), Format::RGB8, {254, 0, 0, 254, 0, 0});
        compareCopy(publishedImage({2, 1, Format::YCbCr709_422_8, {63, 102, 63, 240}}), Format::RGB8, {255, 1, 0, 255, 1, 0});
        // A generic format uses the full range, unless the producer says otherwise.
        ImageSamples generic{2, 1, Format::YCbCr422_8, white};
        generic.color.range = GraphicsColorRange::Limited;
        compareCopy(publishedImage(generic), Format::RGB8, {255, 255, 255, 255, 255, 255});
    }

    void colorsOfALaterVersionAreNotGuessed()
    {
        using namespace GraphicsStandardYcbcr420SourceFixture;
        const std::array<int, 2> strides{6, 8};
        const auto parts = bytes(strides);
        const auto refused = [&](const GraphicsColorDescription& color, const Role chroma) {
            GraphicsSampleComponentLayout described = layout(strides);
            described.channels = graphicsChannelLayout(described).channels;
            described.channels[1].role = chroma;
            GraphicsFrameBuilder builder;
            const auto original = builder.addSourceComponent("original", described,
                {{parts[0].data(), parts[0].size()}, {parts[1].data(), parts[1].size()}});
            builder.addImage("image", original)->color = color;
            const auto frame = builder.publish();
            if (!frame) return false;
            const auto image = imageHandle(frame.value());
            // Each channel can still be read.
            return !GraphicsImageReader(image).isValid() && frame.value().read(image->channels[0]).value(0, 0).has_value();
        };
        const auto matrix = static_cast<GraphicsColorMatrix>(200);
        const auto range = static_cast<GraphicsColorRange>(200);
        QVERIFY(!refused({}, Role::ChromaBlue));
        QVERIFY(refused({matrix, GraphicsColorRange::Full, {}}, Role::ChromaBlue));
        QVERIFY(refused({GraphicsColorMatrix::Bt601, range, {}}, Role::ChromaBlue));
        QVERIFY(refused({}, static_cast<Role>(200)));
        // Red, green and blue need no matrix.
        ImageSamples rgb{1, 1, Format::RGB8, {1, 2, 3}};
        rgb.color.matrix = matrix;
        QCOMPARE(imageCodes(displayableImage(publishedImage(rgb))), Codes({1, 2, 3}));
    }

    void assumedColorsAreNamed()
    {
        using namespace GraphicsStandardYcbcr420SourceFixture;
        const std::array<int, 2> strides{6, 8};
        const auto parts = bytes(strides);
        const auto custom = [&](const GraphicsColorDescription& color) {
            GraphicsSampleComponentLayout described = layout(strides);
            described.channels = graphicsChannelLayout(described).channels;
            described.format.reset();
            described.standardLayoutFormat.reset();
            for (auto& part : described.parts) part.format.reset();
            GraphicsFrameBuilder builder;
            builder.addImage("image", builder.addSourceComponent("original", described,
                {{parts[0].data(), parts[0].size()}, {parts[1].data(), parts[1].size()}}))->color = color;
            return imageHandle(builder.publish().value());
        };
        const auto name = [](const GraphicsImageHandle& image) {
            return NativeImageConversion::graphicsImageFormatName(GraphicsImageReader(image));
        };
        const GraphicsColorDescription full{GraphicsColorMatrix::Bt601, GraphicsColorRange::Full, {}};
        const auto unreported = custom({});
        QCOMPARE(name(unreported), QStringLiteral("YCbCr 8 (BT.601 full range assumed)"));
        QCOMPARE(name(custom({full.matrix, {}, {}})), QStringLiteral("YCbCr 8 (full range assumed)"));
        QCOMPARE(name(custom({{}, GraphicsColorRange::Limited, {}})), QStringLiteral("YCbCr 8 (BT.601 assumed)"));
        QCOMPARE(name(custom(full)), QStringLiteral("YCbCr 8"));
        QCOMPARE(imageCodes(displayableImage(unreported)), imageCodes(displayableImage(custom(full))));

        // The frame does not say what only the display assumes, not even after an edit.
        QVERIFY(unreported->color.matrix == GraphicsColorMatrix::Unspecified);
        GraphicsFrameBuilder builder(unreported.frame());
        (void)builder.edit<std::uint8_t>(unreported->channels[0U]).data();
        const auto edited = imageHandle(builder.publish().value());
        QVERIFY(edited->color.matrix == GraphicsColorMatrix::Unspecified && edited->color.range == GraphicsColorRange::Unspecified);
        QVERIFY(GraphicsImageReader(edited).assumesColor());

        // The names of PFNC state the colors.
        const std::vector<std::uint8_t> pixels{235, 128, 235, 128};
        for (const Format format : {Format::YCbCr422_8, Format::YCbCr709_422_8, Format::YUV422_8})
        {
            const GraphicsImageReader image(publishedImage({2, 1, format, pixels}));
            QVERIFY(image.isValid() && !image.assumesColor());
            QVERIFY(!NativeImageConversion::graphicsImageFormatName(image).contains(QStringLiteral("assumed")));
        }
        QVERIFY(!GraphicsImageReader(publishedImage({2, 1, Format::RGB8, {1, 2, 3, 4, 5, 6}})).assumesColor());
    }

    void editedColorsKeepMatrixAndRange()
    {
        using Matrix = GraphicsColorMatrix;
        using Range = GraphicsColorRange;
        const auto edited = [](const GraphicsImageHandle& image, const int channel) {
            GraphicsFrameBuilder builder(image.frame());
            if (channel < 0) (void)builder.edit<std::uint8_t>(*image).data();
            else (void)builder.edit<std::uint8_t>(image->channels[static_cast<std::size_t>(channel)]).data();
            const auto frame = builder.publish();
            return frame ? imageHandle(frame.value()) : GraphicsImageHandle();
        };
        GraphicsColorDescription reported;
        reported.matrix = Matrix::Bt601;
        const struct
        {
            unsigned code;
            GraphicsColorDescription reported;
            Matrix matrix;
            Range range;
        } cases[]{{0x0210003EU, {}, Matrix::Bt601, Range::Limited}, {0x02100041U, {}, Matrix::Bt709, Range::Limited},
                  {0x021000FAU, {}, Matrix::Bt2020, Range::Limited}, {0x021000FAU, reported, Matrix::Bt601, Range::Limited},
                  // A generic name has a meaning too.
                  {0x0210003BU, {}, Matrix::Bt601, Range::Full}};
        const std::vector<std::uint8_t> bytes{63, 102, 80, 240, 16, 128, 235, 90};
        for (const auto& test : cases)
        {
            ImageSamples samples{4, 1, Format(test.code), bytes};
            samples.color = test.reported;
            const auto original = publishedImage(samples);
            QVERIFY(original);
            // The display reads the generic format directly, so its colors are given here: BT.601 with the full range.
            const Codes colors = test.range == Range::Full
                ? Codes{220, 0, 17, 237, 9, 34, 0, 43, 16, 182, 255, 235} : imageCodes(displayableImage(original));
            for (const int channel : {-1, 0, 1, 2})
            {
                const auto copy = edited(original, channel);
                QVERIFY(copy);
                QCOMPARE(imageCodes(displayableImage(copy)), colors);
                QVERIFY(copy->color.chromaPosition == GraphicsChromaPosition::Unspecified);
                // Editing the first channel takes the name away, and a second edit has nothing to add.
                if (channel <= 0) QVERIFY(copy->color.matrix == test.matrix && copy->color.range == test.range);
                QCOMPARE(imageCodes(displayableImage(edited(copy, 0))), colors);
            }
            QVERIFY(original->color.matrix == test.reported.matrix && original->color.range == test.reported.range);
        }
    }

    void parallelRowsGiveTheSameNumbers()
    {
        constexpr int width = 1201, height = 1003;
        std::vector<std::int16_t> values(static_cast<std::size_t>(width) * height);
        for (std::size_t i = 0U; i < values.size(); ++i) values[i] = static_cast<std::int16_t>(i * 7919U);
        const auto image = publishedImage({width, height, Format::Data16s, bytesOf(values)});
        const auto shown = displayableImage(image);
        QVERIFY(shown);
        QCOMPARE(quint32(imageFormat(shown)), quint32(Format::Data32s));
        const auto codes = imageCodes(shown);
        QCOMPARE(codes.size(), values.size());
        QVERIFY(std::equal(values.begin(), values.end(), codes.begin()));
    }
};

QTEST_GUILESS_MAIN(ImageChannelConversionTests)
#include "ImageChannelConversionTests.moc"
