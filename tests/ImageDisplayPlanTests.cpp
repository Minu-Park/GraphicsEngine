#include "engine/GraphicsFrameInternals.h"
#include "data/GraphicsCpuProcessing.h"
#include "engine/backends/ImageDisplayTransform.h"
#include "engine/backends/ImageHoverSampler.h"
#include "engine/backends/NativeImageConversion.h"
#include "engine/backends/NativePixelDecoding.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QPainter>
#include <QtTest/QtTest>

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <limits>

namespace
{
using Format = GraphicsImagePixelFormat;
using namespace NativeImageConversion;
using namespace ImageDisplayPlan;

// Captured against GraphicsEngine 99c110a1 before the display-plan refactor.
// Each hash covers the source decode, a 1:1 tile and a sampled red-only tile,
// including QImage formats and dimensions but excluding row padding.
constexpr const char* kNativeRasterHashes[] = {
    "2734ed064043f7385dd5ca8c353615da2e4f17e23415bbf82184a2acde8e0b05", // Unknown
    "3f62e975973a7031e7dd9cafcb08c9eeccc311d5a977fb126eedfbf521c04369", // Mono 8
    "cae11b8b1c23eb8f360d9e075abc2c75adaa4f6c66671511fde1a50376a7e596", // Mono 10
    "1cb64297ca8e765c64a12820d6c549744bd57379c6eb71dab8386f7ab83cd130", // Mono 12
    "3a10279ff8785490bb379f7bedd51936ecd93b7bc130e87471e950f096feadbf", // Mono 14
    "de3d9b7acd105fb74e35f05bfe4693b4f6e736362647410ef585728aa941190a", // Mono 16
    "dc667673b890de413df6569d6b173ad59a856574dcabb1cdb3d482993be00bee", // Mono 32
    "76986cf2f78bbb7d7fb9c2e82fa477de12d94ecea5b93e6d90559decdfd1e96e", // Binary
    "406fa0f1a624237e5da473b3bcd72d6562a2455bb59da89015036d84b3562f72", // RGB 24
    "4de758b20df534300f40b97215633e7472fccf1a43dbb4e96d94e646049f4598", // BGR 24
    "5252dbff7c004044c747f8a09b31787c0a5b78454e069cbd70475558a6d98741", // YCbCr 422 8
    "de633a06d2e6695d485854cdcc6fded3978d209da3fdf82270f956b409791df0", // YCbCr 422 CbYCrY 8
    "b95b1863cea97fc717c0138699b6c03359e04ce59267d9e1810a0e88b7d74a93", // RGBA 32
    "834c8b970a5fd8b221c1a3f36084741635be8694d3dad91fb496c61582f26ce0", // RGB 48
    "02827e5d35ade12b73dde6da5f83a2d9ae6bbc68ed7214dc49306666d691893c", // BGR 48
    "40a4ed22e55c2014404edec629bfdbb5c5284dab8d5fc80d277cea4459e6019b", // RGB 10
    "5704a7e9aa9db962f5025f771dbd6541bca96e7dcd3d777844bbf7db9686d7f4", // RGB 12
    "88bcadcabf64ae6facb4d451db7e074146947cf405205f46c8c3c94e6f20ba29", // RGB 14
    "57982848621d5f68fd5ab298a9c1ac2eee434a8d517fbb2be8331efc94163d14", // BGR 10
    "cb7027077bde951f45d9589111d83a59f38de6b1d406b6eb2c1570ceb72c3c1e", // BGR 12
    "1c0287bde977af2f3540716e1d5494808a1dbb56a8841873a29fe3c2fdc51971", // BGR 14
    "6eac90770f8981a1c0f7cd5bc9c1350c56058d259db209e02525932ec324d137", // RGBA 10
    "032576053bdbd59cc1374a271565141f854a917644208516c4f567216256a81d", // RGBA 12
    "21fdb2e5340b6201e1afd9b656ced8a935d457999e412263a0b86ccb6455009f", // RGBA 14
    "b985f2ab88003003f118df956dc3e122865e2d270b025302c1e6b69e0e8e2030", // RGBA 64
    "73b6952b2f94d2b2aa53a56d896c01a94e54a117a1418dc777f869425c8cb76a", // BGRA 32
    "15202a895383665c8726a066aca2dc33587aa938ee02fb6cd80d637ba3a44d8b", // BGRA 10
    "bad1f88c3885773d53261ce8fb4182f20f3cf84631af809e827580bcb87a6df4", // BGRA 12
    "e75d0855faa3993fba12ddbd9ed42fb86d5d35095b10d379edb39b83c3968e4a", // BGRA 14
    "517c621b87cb45f7b64d5e9c185f6f1a9abdfd0d80bfb01ed632cf973e4f2159", // BGRA 64
    "8e96b4e406551911a2987eea7ab782c9052999fa50dcfe2920bf9a459ef37fb7", // RGBX 32
    "1a11c99d48d88ae5bd9e84768cd10848aa062865b5c2c5852aa10b334466994d", // RGBX 10
    "512d70aa8d2c511c36823e3bd1814cda8c58e3b3a0e00ed28ce34bb814d27758", // RGBX 12
    "e71fb2aaa7932f1252809951a9e5f67a580dd057727422624b359cc33035b4aa", // RGBX 14
    "2efc982ce64a6caa6701bf76b230c443c71e66dc06ed1e112ef64ca83b0e081a", // RGBX 64
    "17df488e8544dc4e0aed4b9ff2a7d0006f28bd877be47d04fa85eeb3b90f64b4", // Bayer GR 8
    "4fa356b0df027c886d85a57ba5a137b92c9a6e9e1875e9676707ba5b4f95ee19", // Bayer GR 10
    "fffdacf48009c53cea96ac8b6980fdb8707b9c3fdadc463fb201c57dc6ebd2a4", // Bayer GR 12
    "71127547f3bf077c89bfb630ff2864cea37cfee9ab812beb1e8fec2c96807bd3", // Bayer GR 14
    "90dc0fa5e095eba564ae4d5e2604d98c4263700b5b591ff2749805e501591bf3", // Bayer GR 16
    "1d95f969e038ea2a0c943ac2f1bc9e12ee41b053a34dc0807b490fd4ba63455d", // Bayer RG 8
    "0bd5bed76ce3e6148213aead40f0abe9200568ce32e3ee058018730123a1afe4", // Bayer RG 10
    "e705539be01ec0614d16757b8550de33faae3ea5374e7e9707f9cebf5d0c2d7e", // Bayer RG 12
    "04369126c276e705edd1936db249cfb520d07adc1ebdfd88619e571792636e43", // Bayer RG 14
    "9170bbaabb0237d2cba634559a84ab5f257d5ad456a8cd515146a91757b37e5b", // Bayer RG 16
    "e27436a83bbe8bb3e748520d27153fbc1ba5ecd5c4bb01cdb6e1b6eb14c04cd7", // Bayer GB 8
    "ee83faaa7a5b75170bb24769ef420191e52a5e9deeb647fc7f24b76ff4f337a6", // Bayer GB 10
    "ac8d87644e45eddb428310771af2312ff67b4c771d01e1916df62c7e165945c2", // Bayer GB 12
    "67ce94f0c4ccadc158c341ee75debadeda84435481cd58ad018d05e03a27803d", // Bayer GB 14
    "e171fe4630359e547ae0170cafcf1bfd0b80ff54c3b2803a4ced0eadf7bfb01f", // Bayer GB 16
    "0cae2f7b9988ecdf70364f7c623cfebfc82340a98adf3a617c8cacc05cb5067e", // Bayer BG 8
    "bcf053a25218fdb8ec3b03f548f858711c292950d791bd09d0fcd914f18aa5a5", // Bayer BG 10
    "72fed6c35505dac92a0d5fcc4d06492a62f1438bb6bff269f1cb56ab7312427b", // Bayer BG 12
    "bad93adcc20826e005ffc4fc28250f2ff630a1dd2729e571173c8d777b444ce8", // Bayer BG 14
    "2b79b59b2ac85509598c20a86c06f7cfead2df7408c5d24fea90ae505b70d5e8", // Bayer BG 16
    "8861cd4926d01687c9dccc1e132de78607950a32f8f2aa64e5cb4b60b1d86c7c", // BiColor RGBG 8
    "cc59902d207e0e31fe4ea08b10d9f424eb3ca13f5e3a98f27999d8d1404f1233", // BiColor RGBG 10
    "e96cbc8d4baaea38a252898157534a96c49a5bd0d4158677e6d0d534c550c941", // BiColor RGBG 12
    "48967526055b634a5f891d0a09a13a518e32e3252ff0fdd85eb0281a54f68efd", // BiColor GRGB 8
    "0ae774c8b11839cdbfda5764dc68701732f591441cb854f163668e900a16c2d9", // BiColor GRGB 10
    "3189b5e317e5dc867bd6ca77fc464e8132587d84aa2447933e43043305eb679b", // BiColor GRGB 12
    "ea206733f68feba9637b2e6c57a3da8406427792c3415eb110585983f8e2bade", // BiColor BGRG 8
    "776ca9779a04e1442029110cb9f25b6acc2ffdd716def2aae0fab5edaa54db72", // BiColor BGRG 10
    "d1374046802be3f3edaf5b5d376c2d8fbb7bed7a3b76aeced13eaef4a07000d9", // BiColor BGRG 12
    "30e1f17a44ed1ec338caea47debcd9dc32c330f4e72f117ee1401773ef127c21", // BiColor GBGR 8
    "0ebdaba8a407e886eb32046db19d9f288d7f1ce06819655a781109566eeb9c37", // BiColor GBGR 10
    "1992b66c453b20d020c423ac3660cdf1423ec71f5df07ef9c87b3266f3921437", // BiColor GBGR 12
    "2734ed064043f7385dd5ca8c353615da2e4f17e23415bbf82184a2acde8e0b05", // Raw
    "984f7b5601a986050f69e4ce98e3059c4a7a071b3848fad53966484d34d3347a", // JPEG
    "bb4829fa607462dbaff61a25c7ae57ca3eb0e1026a1f06b087be77c49d069c84", // Mono 32 Signed
    "3694a05a0a1ba2138867606cbc312a7be3949bf20ce70751402755a14cb6b160", // Mono 32 Float
    // Independent RGB byte oracle: B,G,R,X row order, full/crop/nearest
    // red-only RGB888 output. Same synthetic input pattern as RGBX above.
    "a5a089d37512416a8e3d309126b185bb955e2e648e95e1fed9f5cddb1ff636eb", // BGRX 32
};
static_assert(std::size(kNativeRasterHashes) == graphics_image_detail::PixelFormatTable::kFormatCount);

using D = Decoder;
using H = Hover;
struct NativeExpectation
{
    Decoder decoder;
    QImage::Format sample;
    Hover hover;
    int alignment;
    quint8 monoBits = 0;
    const ImageRenderingPolicy::Profile* profile = nullptr;
};

constexpr NativeExpectation kNativePlans[] = {
    {D::None, QImage::Format_Invalid, H::None, 1}, // Unknown
    {D::SourceView, QImage::Format_Grayscale8, H::Scalar, 1, 8}, // Mono 8
    {D::PackedMono, QImage::Format_Grayscale16, H::Scalar, 4, 10}, // Mono 10
    {D::PackedMono, QImage::Format_Grayscale16, H::Scalar, 2, 12}, // Mono 12
    {D::PackedMono, QImage::Format_Grayscale16, H::Scalar, 4, 14}, // Mono 14
    {D::SourceView, QImage::Format_Grayscale16, H::Scalar, 1, 16}, // Mono 16
    {D::WideScalar, QImage::Format_Grayscale8, H::WideScalar, 1, 8}, // Mono 32
    {D::Binary, QImage::Format_Grayscale8, H::Scalar, 8, 8}, // Binary
    {D::SourceView, QImage::Format_RGB888, H::PackedRgb8, 1}, // RGB 24
    {D::SourceView, QImage::Format_BGR888, H::PackedRgb8, 1}, // BGR 24
    {D::YCbCr422, QImage::Format_RGBA8888, H::YCbCr, 2}, // YCbCr 422 8
    {D::YCbCr422, QImage::Format_RGBA8888, H::YCbCr, 2}, // YCbCr 422 CbYCrY 8
    {D::Rgba32View, QImage::Format_RGBA8888, H::PackedRgb8, 1}, // RGBA 32
    {D::InterleavedRgb, QImage::Format_RGB888, H::RgbFullDepth, 1}, // RGB 48
    {D::InterleavedRgb, QImage::Format_RGB888, H::RgbFullDepth, 1}, // BGR 48
    {D::PackedRgb, QImage::Format_RGB888, H::RgbFullDepth, 4}, // RGB 10
    {D::PackedRgb, QImage::Format_RGB888, H::RgbFullDepth, 2}, // RGB 12
    {D::PackedRgb, QImage::Format_RGB888, H::RgbFullDepth, 4}, // RGB 14
    {D::PackedRgb, QImage::Format_RGB888, H::RgbFullDepth, 4}, // BGR 10
    {D::PackedRgb, QImage::Format_RGB888, H::RgbFullDepth, 2}, // BGR 12
    {D::PackedRgb, QImage::Format_RGB888, H::RgbFullDepth, 4}, // BGR 14
    {D::PackedRgb, QImage::Format_RGBA8888, H::RgbFullDepth, 1}, // RGBA 10
    {D::PackedRgb, QImage::Format_RGBA8888, H::RgbFullDepth, 1}, // RGBA 12
    {D::PackedRgb, QImage::Format_RGBA8888, H::RgbFullDepth, 1}, // RGBA 14
    {D::InterleavedRgb, QImage::Format_RGBA8888, H::RgbFullDepth, 1}, // RGBA 64
    {D::InterleavedRgb, QImage::Format_RGBA8888, H::PackedRgb8, 1}, // BGRA 32
    {D::PackedRgb, QImage::Format_RGBA8888, H::RgbFullDepth, 1}, // BGRA 10
    {D::PackedRgb, QImage::Format_RGBA8888, H::RgbFullDepth, 1}, // BGRA 12
    {D::PackedRgb, QImage::Format_RGBA8888, H::RgbFullDepth, 1}, // BGRA 14
    {D::InterleavedRgb, QImage::Format_RGBA8888, H::RgbFullDepth, 1}, // BGRA 64
    {D::InterleavedRgb, QImage::Format_RGB888, H::PackedRgb8, 1}, // RGBX 32
    {D::PackedRgb, QImage::Format_RGB888, H::RgbFullDepth, 1}, // RGBX 10
    {D::PackedRgb, QImage::Format_RGB888, H::RgbFullDepth, 1}, // RGBX 12
    {D::PackedRgb, QImage::Format_RGB888, H::RgbFullDepth, 1}, // RGBX 14
    {D::InterleavedRgb, QImage::Format_RGB888, H::RgbFullDepth, 1}, // RGBX 64
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2, 0, &ImageRenderingPolicy::kBayer8}, // Bayer GR 8
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 4}, // Bayer GR 10
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2}, // Bayer GR 12
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 4}, // Bayer GR 14
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2}, // Bayer GR 16
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2, 0, &ImageRenderingPolicy::kBayer8}, // Bayer RG 8
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 4}, // Bayer RG 10
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2}, // Bayer RG 12
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 4}, // Bayer RG 14
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2}, // Bayer RG 16
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2, 0, &ImageRenderingPolicy::kBayer8}, // Bayer GB 8
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 4}, // Bayer GB 10
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2}, // Bayer GB 12
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 4}, // Bayer GB 14
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2}, // Bayer GB 16
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2, 0, &ImageRenderingPolicy::kBayer8}, // Bayer BG 8
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 4}, // Bayer BG 10
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2}, // Bayer BG 12
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 4}, // Bayer BG 14
    {D::Bayer, QImage::Format_RGB888, H::BayerRaw, 2}, // Bayer BG 16
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor RGBG 8
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor RGBG 10
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor RGBG 12
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor GRGB 8
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor GRGB 10
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor GRGB 12
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor BGRG 8
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor BGRG 10
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor BGRG 12
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor GBGR 8
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor GBGR 10
    {D::BiColor, QImage::Format_RGB888, H::BiColorRaw, 2}, // BiColor GBGR 12
    {D::None, QImage::Format_Invalid, H::None, 1}, // Raw
    {D::Jpeg, QImage::Format_Invalid, H::JpegRaster, 1}, // JPEG
    {D::WideScalar, QImage::Format_Grayscale8, H::WideScalar, 1, 8}, // Mono 32 Signed
    {D::WideScalar, QImage::Format_Grayscale8, H::WideScalar, 1, 8}, // Mono 32 Float
    {D::InterleavedRgb, QImage::Format_RGB888, H::PackedRgb8, 1}, // BGRX 32
};
static_assert(std::size(kNativePlans) == graphics_image_detail::PixelFormatTable::kFormatCount);

void addNativeRows()
{
    QTest::addColumn<int>("formatCode");
    for (const auto& info : graphics_image_detail::PixelFormatTable::kFormats)
        QTest::newRow(info.name) << static_cast<int>(info.format);
}

GraphicsImage makeSource(const Format format, const int rowPadding = 0)
{
    GraphicsImage source;
    source.width = 16;
    source.height = 10;
    source.pixelFormat = format;
    GraphicsFrameAssembler builder;
    if (format == Format::Jpeg)
    {
        source.stride = source.width;
        // A flat gray scan exercises JPEG decode without IDCT rounding differences.
        QImage input(source.width, source.height, QImage::Format_Grayscale8);
        input.fill(128);
        QByteArray bytes;
        QBuffer device(&bytes);
        if (!device.open(QIODevice::WriteOnly) || !input.save(&device, "JPEG"))
            return {};
        auto region = builder.reserve<std::uint8_t>(bytes.size()).value();
        std::memcpy(region.data(), bytes.constData(), bytes.size());
        source.pixels = builder.seal(std::move(region));
        return source;
    }
    const auto& info = graphicsImagePixelFormatInfo(format);
    source.stride = source.width * std::max(8, info.packedBitsPerPixel()) / 8 + rowPadding;
    if (format == Format::Binary)
        source.stride = source.width / 8 + rowPadding;
    auto region = builder.reserve<std::uint8_t>(
        source.stride * source.height, alignof(std::uint32_t)).value();
    for (int y = 0; y < source.height; ++y)
    {
        auto* row = region.data() + y * source.stride;
        for (int x = 0; x < source.stride; ++x)
            row[x] = static_cast<std::uint8_t>(x * 71 + y * 29 + x * y * 11 + 17);
        if (format == Format::Mono32Float)
        {
            for (int x = 0; x < source.width; ++x)
            {
                const float value = static_cast<float>(x * x - 13 * y) * 0.5F;
                std::memcpy(row + x * sizeof(value), &value, sizeof(value));
            }
        }
    }
    source.pixels = builder.seal(std::move(region));
    return source;
}

void addRaster(QCryptographicHash& hash, const QImage& image)
{
    hash.addData(QByteArray::number(image.format()) + ','
                 + QByteArray::number(image.width()) + ',' + QByteArray::number(image.height()) + ':');
    const qsizetype rowBytes = (static_cast<qsizetype>(image.width()) * image.depth() + 7) / 8;
    for (int y = 0; y < image.height(); ++y)
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(image.constScanLine(y)), rowBytes));
}

void compareProfile(const ImageRenderingPolicy::Profile* actual, const ImageRenderingPolicy::Profile* expected)
{
    // Inline constants have distinct addresses in a Windows DLL and its consumer.
    QCOMPARE(actual != nullptr, expected != nullptr);
    if (!actual)
        return;
    QCOMPARE(actual->guiSetupMs, expected->guiSetupMs);
    QCOMPARE(actual->guiMsPerMegapixel, expected->guiMsPerMegapixel);
    QCOMPARE(actual->tileLeadSetupMs, expected->tileLeadSetupMs);
    QCOMPARE(actual->tileMsPerMegapixel, expected->tileMsPerMegapixel);
    QCOMPARE(actual->fullMsPerMegapixel, expected->fullMsPerMegapixel);
    QCOMPARE(actual->enterMarginMs, expected->enterMarginMs);
    QCOMPARE(actual->retainMarginMs, expected->retainMarginMs);
    QCOMPARE(actual->unpackedMono, expected->unpackedMono);
}
}

class ImageDisplayPlanTests final : public QObject
{
    Q_OBJECT

private slots:
    void declaredRasterCoverageReadout()
    {
        using State = GraphicsRasterSampleCoverage;
        using Regions = std::vector<GraphicsRasterCoverageRegion>;
        // The same zero means three different things only because the producer
        // explicitly reported coverage. Every row, including padding, is present.
        const std::uint8_t rows[]{0, 42, 0, 0, 5, 0xA1, 6, 7, 255, 9, 10, 0xB2};
        const std::uint8_t crop[]{0, 42, 6, 7};
        GraphicsSampleComponentLayout layout;
        layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
        layout.extent = GraphicsSampleExtent{5U, 2U};
        layout.parts.resize(1U);
        auto& part = layout.parts.front();
        part.kind = GraphicsSampleStorageKind::Raster;
        part.extent = layout.extent;
        part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 48U};
        part.byteOrder = GraphicsSampleByteOrder::NotApplicable;

        GraphicsFrameBuilder builder;
        auto original = builder.addSourceComponent("original", layout, {{rows, sizeof(rows)}});
        original.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U, Regions{
            {0, 0, 2, 2, State::Measured},
            {2, 0, 1, 2, State::Unavailable},
            {3, 0, 1, 1, State::Unknown}}};
        builder.addSourceImageView("alias", "original", 0U);
        const GraphicsImageSource cropSource{crop, 2, 2, Format::Mono8, 2, sizeof(crop)};
        auto derived = builder.addImage("crop", cropSource);
        derived.descriptor().derivedFromSources.push_back({"original", 0U});
        derived.descriptor().rasterCoverage =
            GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}};
        auto unknown = builder.addImage("unknown", cropSource);
        unknown.descriptor().rasterCoverage = GraphicsRasterCoverageReport{};
        builder.addSourceComponent("legacy", layout, {{rows, sizeof(rows)}});
        builder.addSourceImageView("legacy-alias", "legacy", 0U);

        const auto published = builder.publish();
        QVERIFY(published);
        const auto& frame = published.value();
        QCOMPARE(frame.images().size(), std::size_t(4));
        const auto view = frame.imageRasterCoverage("alias");
        QVERIFY(view && view->resourceId == "original");
        const auto& image = frame.images()[0].payload;
        const auto plan = resolve(image, {});
        const std::array<const char*, 10> full{
            "Mono 0", "Mono 42", "Unavailable", "Unknown coverage", "Unknown coverage",
            "Mono 6", "Mono 7", "Unavailable", "Unknown coverage", "Unknown coverage"};
        const std::array<const char*, 10> compact{
            "0", "42", "Unavailable", "Unknown", "Unknown",
            "6", "7", "Unavailable", "Unknown", "Unknown"};
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 5; ++x)
            {
                const QPoint p(x, y);
                QCOMPARE(ImageHoverSampler::nativeHoverText(image, plan, p, {}, view),
                    QStringLiteral("X%1 Y%2 | %3").arg(x).arg(y).arg(QString::fromLatin1(full[y * 5 + x])));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(image, plan, p, view),
                    QString::fromLatin1(compact[y * 5 + x]));
            }

        // An independent measured crop uses its own coverage, not the original
        // grid; explicit unknown and an unreported alias remain distinct.
        const auto complete = frame.imageRasterCoverage("crop");
        QVERIFY(complete && complete->resourceId == "crop");
        const auto& cropped = frame.images()[1].payload;
        const auto croppedPlan = resolve(cropped, {});
        QCOMPARE(ImageHoverSampler::nativeHoverText(cropped, croppedPlan, QPoint(0, 0), {}, complete),
                 QStringLiteral("X0 Y0 | Mono 0"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(cropped, croppedPlan, QPoint(1, 1), complete),
                 QStringLiteral("7"));
        const auto unconfirmed = frame.imageRasterCoverage("unknown");
        QVERIFY(unconfirmed && unconfirmed->resourceId == "unknown");
        const auto& unknownImage = frame.images()[2].payload;
        const auto unknownPlan = resolve(unknownImage, {});
        QCOMPARE(ImageHoverSampler::nativeHoverText(unknownImage, unknownPlan, QPoint(0, 0), {}, unconfirmed),
                 QStringLiteral("X0 Y0 | Unknown coverage"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(unknownImage, unknownPlan, QPoint(0, 0), unconfirmed),
                 QStringLiteral("Unknown"));
        const auto legacy = frame.imageRasterCoverage("legacy-alias");
        QVERIFY(!legacy);
        const auto& legacyImage = frame.images()[3].payload;
        const auto legacyPlan = resolve(legacyImage, {});
        QCOMPARE(ImageHoverSampler::nativeHoverText(legacyImage, legacyPlan, QPoint(2, 0), {}, legacy),
                 QStringLiteral("X2 Y0 | Mono 0"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(legacyImage, legacyPlan, QPoint(2, 0), legacy),
                 QStringLiteral("0"));
        const auto& bytes = frame.firstSourceComponent()->payload.partBytes.front();
        QCOMPARE(bytes.size(), sizeof(rows));
        QVERIFY(std::equal(bytes.begin(), bytes.end(), std::begin(rows)));
        QCOMPARE(image.data(), bytes.data());
    }

    void measuredCoverageKeepsNumericValidityIndependent()
    {
        const float values[]{0.0F, std::numeric_limits<float>::quiet_NaN(), 12.25F, 9.0F};
        GraphicsFrameBuilder builder;
        const GraphicsImageSource source{values, 2, 2, Format::Mono32Float, 8, sizeof(values)};
        auto image = builder.addImage("complete", source);
        image.descriptor().rasterCoverage =
            GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}};
        const auto published = builder.publish();
        QVERIFY(published);
        const auto& frame = published.value();
        const auto coverage = frame.imageRasterCoverage("complete");
        QVERIFY(coverage && coverage->resourceId == "complete");
        const auto& payload = frame.firstImage()->payload;
        const auto plan = resolve(payload, {});
        QCOMPARE(ImageHoverSampler::nativeHoverText(payload, plan, QPoint(0, 0), {}, coverage),
                 QStringLiteral("X0 Y0 | Mono 0"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(payload, plan, QPoint(0, 0), coverage),
                 QStringLiteral("0"));
        QCOMPARE(ImageHoverSampler::nativeHoverText(payload, plan, QPoint(1, 0), {}, coverage),
                 QStringLiteral("X1 Y0 | Mono --"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(payload, plan, QPoint(1, 0), coverage),
                 QStringLiteral("\u2014"));
        QCOMPARE(ImageHoverSampler::nativeHoverText(payload, plan, QPoint(1, 0), {}, coverage),
                 ImageHoverSampler::nativeHoverText(payload, plan, QPoint(1, 0)));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(payload, plan, QPoint(0, 1), coverage),
                 ImageHoverSampler::nativePixelValueText(payload, plan, QPoint(0, 1)));
    }

    void floatingConfidenceHoverKeepsExactValuesAndCoverage()
    {
        using State = GraphicsRasterSampleCoverage;
        const float values[]{0.0F, 0.5F, 0x1.000002p-1F, 1.0F, 0.0F, 0.0F};
        const GraphicsImageSource source{values, 6, 1, Format::Mono32Float,
                                         static_cast<int>(sizeof(values)), sizeof(values)};
        GraphicsFrameBuilder builder;
        auto confidence = builder.addImage("confidence", source);
        confidence.descriptor().capture.content = GraphicsContentKind::Confidence;
        confidence.descriptor().rasterCoverage = GraphicsRasterCoverageReport{
            std::nullopt, std::vector<GraphicsRasterCoverageRegion>{
                {0, 0, 4, 1, State::Measured},
                {4, 0, 1, 1, State::Unavailable},
                {5, 0, 1, 1, State::Unknown}}};
        auto unreported = builder.addImage("confidence-unreported", source);
        unreported.descriptor().capture.content = GraphicsContentKind::Confidence;
        builder.addImage("mono", source);

        const auto published = builder.publish();
        QVERIFY(published);
        const auto& frame = published.value();
        QCOMPARE(frame.images().size(), std::size_t(3));
        const auto full = [&](const auto& resource, int x) {
            return ImageHoverSampler::nativeHoverText(
                resource.payload, resolve(resource.payload, {}), QPoint(x, 0), {},
                frame.imageRasterCoverage(resource.descriptor.id), resource.descriptor.capture.content);
        };
        const auto compact = [&](const auto& resource, int x) {
            return ImageHoverSampler::nativePixelValueText(
                resource.payload, resolve(resource.payload, {}), QPoint(x, 0),
                frame.imageRasterCoverage(resource.descriptor.id));
        };
        const auto& reported = frame.images()[0];
        const auto& noReport = frame.images()[1];
        const auto& mono = frame.images()[2];
        QCOMPARE(full(reported, 0), QStringLiteral("X0 Y0 | Confidence 0"));
        QCOMPARE(full(reported, 1), QStringLiteral("X1 Y0 | Confidence 0.5"));
        QCOMPARE(full(reported, 2), QStringLiteral("X2 Y0 | Confidence 0.50000006"));
        QCOMPARE(full(reported, 3), QStringLiteral("X3 Y0 | Confidence 1"));
        QCOMPARE(full(reported, 4), QStringLiteral("X4 Y0 | Unavailable"));
        QCOMPARE(full(reported, 5), QStringLiteral("X5 Y0 | Unknown coverage"));
        QCOMPARE(full(noReport, 4), QStringLiteral("X4 Y0 | Confidence 0"));
        QCOMPARE(full(mono, 2), QStringLiteral("X2 Y0 | Mono 0.50000006"));
        QCOMPARE(full(mono, 4), QStringLiteral("X4 Y0 | Mono 0"));
        QCOMPARE(compact(reported, 1), QStringLiteral("0.5"));
        QCOMPARE(compact(reported, 2), QStringLiteral("0.5"));
        QCOMPARE(compact(reported, 4), QStringLiteral("Unavailable"));
        QCOMPARE(compact(reported, 5), QStringLiteral("Unknown"));
        QCOMPARE(compact(noReport, 4), QStringLiteral("0"));
    }

    void nativeRasterIdentity_data() { addNativeRows(); }

    void nativeRasterIdentity()
    {
        QFETCH(int, formatCode);
        const auto format = static_cast<Format>(formatCode);
        const auto source = makeSource(format);
        const Plan plan = resolve(source, {});
        QImage buffer;
        const auto full = convertGraphicsImageToQImage(source, plan, buffer, {}, 1);
        QCOMPARE(full.isNull(), format == Format::Unknown || format == Format::Raw);
        const QRect tileRect = normalizedNativeTileRect(source, plan, QRect(3, 3, 7, 5));
        const auto& info = graphicsImagePixelFormatInfo(format);
        QCOMPARE(tileRect.isValid(), info.componentBits != 0 && plan.decoder != Decoder::SourceView);
        const ImageColorView redOnly{ColorLayerModel::RGB, 1U};
        const auto tile = convertNativeTile(source, plan, tileRect, tileRect.size(), {}, 1);
        const auto sampled = convertNativeTile(
            source, resolve(source, redOnly), tileRect, QSize(3, 2), redOnly, 1);
        QCOMPARE(tile.isNull(), !tileRect.isValid());
        QCOMPARE(sampled.isNull(), !tileRect.isValid());
        QCryptographicHash hash(QCryptographicHash::Sha256);
        addRaster(hash, full);
        addRaster(hash, tile);
        addRaster(hash, sampled);
        QCOMPARE(hash.result().toHex(), QByteArray(kNativeRasterHashes[formatCode]));
    }

    void monoWindowRasterIdentity_data()
    {
        QTest::addColumn<Format>("format");
        QTest::addColumn<GraphicsImagePacking>("alignment");
        QTest::addColumn<int>("padding");
        QTest::addColumn<int>("declaredBits");
        QTest::addColumn<QByteArray>("expectedHash");
        using A = GraphicsImagePacking;
        // Captured on 15880cf, including raster format and size in each hash.
        QTest::newRow("packed10") << Format::Mono10 << A::Packed << 0 << 0
            << QByteArray("3d7560e5b275939c496e44d658f2b7477e44a272a16874019ef1c75ad5d9fdd7");
        QTest::newRow("packed12") << Format::Mono12 << A::Packed << 0 << 0
            << QByteArray("0d1dfe5609e51d06bcdf6addf39779e4b966f00e9b7bc526aefac504217fa15e");
        QTest::newRow("packed14") << Format::Mono14 << A::Packed << 0 << 0
            << QByteArray("532c7bffdcc655457f0a0b1973e0a576c0719ef073987087a01f817a113d2bbf");
        QTest::newRow("10-lsb") << Format::Mono10 << A::LowBits << 16 << 0
            << QByteArray("438a44d9d3bf9ccb86f8233fde009858f1b1b13a2b6d192501571e4e0e21218d");
        QTest::newRow("10-msb") << Format::Mono10 << A::HighBits << 16 << 0
            << QByteArray("76ce117181c75c356b0c3eb2a81b45dd03d665e90eb0fbdeb0d721d1ecfd9531");
        QTest::newRow("12-lsb") << Format::Mono12 << A::LowBits << 16 << 0
            << QByteArray("459414edd3414c0348bb595b09c37869c167c99d4521dd1643da1f7a76d0e3f3");
        QTest::newRow("12-msb") << Format::Mono12 << A::HighBits << 16 << 0
            << QByteArray("aaec2f53117af296111b0cf8d86e8ea5e473b69e2c94534f060c51db083e5f22");
        QTest::newRow("12-packed-declared-10") << Format::Mono12 << A::Packed << 0 << 10
            << QByteArray("fa2efd66d17bf01fb3e21744d03202e5448df74331f138235b1772a8911677d1");
        QTest::newRow("16-container-declared-12") << Format::Mono16 << A::Packed << 0 << 12
            << QByteArray("9d792737044a7fae2f77fb40f542363dee73869e837aedfecf3ddf4222c6e9b2");
    }

    void monoWindowRasterIdentity()
    {
        QFETCH(Format, format);
        QFETCH(GraphicsImagePacking, alignment);
        QFETCH(int, padding);
        QFETCH(int, declaredBits);
        QFETCH(QByteArray, expectedHash);
        auto source = makeSource(format, padding);
        --source.width;
        source.packing = alignment;
        source.declaredMonoSourceBits = static_cast<quint8>(declaredBits);
        QVERIFY(source.isValid());

        QImage buffer;
        ImageDisplayTransform transform;
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (const ImageColorView view : {
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 8, 0},
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 8, 5},
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 3, 2},
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 1, 15}})
        {
            const Plan plan = resolve(source, view);
            for (const QSize& size : {QSize(), QSize(7, 4)})
            {
                transform.setNativeSourceImage(source, plan, buffer, size, 1);
                const auto display = transform.displayImage();
                QCOMPARE(display.format(), QImage::Format_Grayscale8);
                addRaster(hash, display);
            }
            if (plan.tile.componentBits != 0)
            {
                // Odd origin and right edge exercise grid alignment and a partial group.
                const QRect request(3, 3, 12, 5);
                for (const QSize& size : {QSize(), QSize(5, 3)})
                {
                    const auto display = convertNativeTile(source, plan, request, size, view, 1);
                    QCOMPARE(display.format(), QImage::Format_Grayscale8);
                    addRaster(hash, display);
                }
            }
        }
        QCOMPARE(hash.result().toHex(), expectedHash);
    }

    void packedStrideEdgeTilesReadLikeFullFrameAndHover_data()
    {
        QTest::addColumn<Format>("format");
        QTest::addColumn<GraphicsImagePacking>("alignment");
        QTest::addColumn<int>("width");
        using A = GraphicsImagePacking;
        // Widths whose narrow right-edge tiles span exactly 2 bytes per pixel,
        // which a byte-extent rule would mistake for 16-bit words.
        for (const A alignment : {A::Packed, A::LowBits, A::HighBits, A::PackedPairs})
        {
            const char* name = alignment == A::Packed ? "packed"
                : alignment == A::LowBits ? "lsb" : alignment == A::HighBits ? "msb" : "pairs";
            QTest::newRow(qPrintable(QStringLiteral("10-%1-w13").arg(name))) << Format::Mono10 << alignment << 13;
            QTest::newRow(qPrintable(QStringLiteral("12-%1-w15").arg(name))) << Format::Mono12 << alignment << 15;
            if (alignment != A::PackedPairs)
                QTest::newRow(qPrintable(QStringLiteral("14-%1-w7").arg(name))) << Format::Mono14 << alignment << 7;
        }
    }

    void packedStrideEdgeTilesReadLikeFullFrameAndHover()
    {
        QFETCH(Format, format);
        QFETCH(GraphicsImagePacking, alignment);
        QFETCH(int, width);
        const int bits = graphicsImagePixelFormatInfo(format).componentBits;
        GraphicsImage source;
        source.width = width;
        source.height = 4;
        source.pixelFormat = format;
        source.packing = alignment;
        source.stride = static_cast<int>(GraphicsImageValidation::minimumRowBytes(format, alignment, width));
        GraphicsFrameAssembler builder;
        auto region = builder.reserve<std::uint8_t>(
            source.stride * source.height, alignof(std::uint32_t)).value();
        for (int i = 0; i < source.stride * source.height; ++i)
            region.data()[i] = static_cast<std::uint8_t>(i * 97 + 41);
        source.pixels = builder.seal(std::move(region));
        QVERIFY(source.isValid());

        for (const ImageColorView view : {ImageColorView{ColorLayerModel::Mono, 0, 16, 8, 0},
                                          ImageColorView{ColorLayerModel::Mono, 0, 16, 8, 16}})
        {
            const Plan plan = resolve(source, view);
            QCOMPARE(plan.stage, Stage::MonoWindow);
            QCOMPARE(plan.tile.storedBitsPerPixel, GraphicsImageValidation::storedBitsPerPixel(format, alignment));
            QImage buffer;
            ImageDisplayTransform transform;
            transform.setNativeSourceImage(source, plan, buffer, {}, 1);
            const QImage full = transform.displayImage();
            QCOMPARE(full.size(), QSize(width, source.height));
            const int shift = plan.view.monoShift;
            const int mask = (1 << plan.view.monoWindowBits) - 1;
            for (int edgeWidth = 1; edgeWidth <= 3; ++edgeWidth)
            {
                const QRect rect = normalizedNativeTileRect(
                    source, plan, QRect(width - edgeWidth, 0, edgeWidth, source.height));
                const QImage tile = convertNativeTile(source, plan, rect, {}, view, 1);
                QCOMPARE(tile.size(), rect.size());
                for (int y = rect.top(); y <= rect.bottom(); ++y)
                {
                    const auto* line = source.data() + static_cast<std::size_t>(y) * source.stride;
                    for (int x = rect.left(); x <= rect.right(); ++x)
                    {
                        const unsigned code = NativePixelDecoding::readComponent(
                            line, x, bits, alignment);
                        const auto expected = static_cast<int>((code >> shift) & mask);
                        QCOMPARE(int(full.constScanLine(y)[x]), expected);
                        QCOMPARE(int(tile.constScanLine(y - rect.top())[x - rect.left()]), expected);
                        QCOMPARE(ImageHoverSampler::nativePixelValueText(source, plan, QPoint(x, y)),
                                 QString::number(code));
                    }
                }
            }
        }
    }

    void biColorReadoutRetainsExactlyTwoCodes_data()
    {
        QTest::addColumn<Format>("format");
        QTest::addColumn<GraphicsImagePacking>("packing");
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("greenFirst");
        QTest::addColumn<bool>("redFirst");
        struct Phase {
            const char* name;
            std::array<Format, 3> formats;
            bool greenFirst, redFirst;
        };
        const Phase phases[] = {
            {"rgbg", {Format::BiColorRGBG8, Format::BiColorRGBG10, Format::BiColorRGBG12}, false, true},
            {"grgb", {Format::BiColorGRGB8, Format::BiColorGRGB10, Format::BiColorGRGB12}, true, true},
            {"bgrg", {Format::BiColorBGRG8, Format::BiColorBGRG10, Format::BiColorBGRG12}, false, false},
            {"gbgr", {Format::BiColorGBGR8, Format::BiColorGBGR10, Format::BiColorGBGR12}, true, false},
        };
        using P = GraphicsImagePacking;
        const int depths[] = {8, 10, 12};
        for (const auto& phase : phases)
            for (std::size_t n = 0; n < phase.formats.size(); ++n)
                for (const auto packing : {P::Packed, P::LowBits, P::HighBits})
                {
                    if (depths[n] == 8 && packing != P::Packed) continue;
                    const char* layout = packing == P::Packed ? "packed" : packing == P::LowBits ? "low" : "high";
                    QTest::newRow(qPrintable(QStringLiteral("%1-%2-%3").arg(QString::fromLatin1(phase.name))
                        .arg(depths[n]).arg(QString::fromLatin1(layout))))
                        << phase.formats[n] << packing << depths[n] << phase.greenFirst << phase.redFirst;
                }
    }

    void biColorReadoutRetainsExactlyTwoCodes()
    {
        QFETCH(Format, format);
        QFETCH(GraphicsImagePacking, packing);
        QFETCH(int, bits);
        QFETCH(bool, greenFirst);
        QFETCH(bool, redFirst);
        constexpr int width = 3, height = 2;
        const int storedBits = packing == GraphicsImagePacking::Packed ? bits : 16;
        const int active = (width * 2 * storedBits + 7) / 8;
        GraphicsImage source;
        source.width = width; source.height = height; source.stride = active + 4;
        source.pixelFormat = format; source.packing = packing;
        GraphicsFrameAssembler assembler;
        auto region = assembler.reserve<std::uint8_t>(source.stride * height, 4U).value();
        const auto original = [&](const int y, const int x, const bool green) {
            return (1U << (bits - (green ? 1 : 2))) + static_cast<unsigned>(x + 3 * y);
        };
        for (int y = 0; y < height; ++y)
        {
            auto* row = region.data() + y * source.stride;
            std::fill(row, row + active, std::uint8_t{0});
            std::fill(row + active, row + source.stride, std::uint8_t{0xA5});
            for (int x = 0; x < width; ++x)
                for (int component = 0; component < 2; ++component)
                {
                    const bool green = (component == 0) == greenFirst;
                    auto code = original(y, x, green);
                    if (packing == GraphicsImagePacking::HighBits) code <<= 16 - bits;
                    const int first = (x * 2 + component) * storedBits;
                    for (int bit = 0; bit < storedBits; ++bit)
                        if (code & (1U << bit))
                            row[(first + bit) / 8] |= static_cast<std::uint8_t>(1U << ((first + bit) % 8));
                }
        }
        source.pixels = assembler.seal(std::move(region));
        QVERIFY(source.isValid());
        const auto plan = ImageDisplayPlan::resolve(source, {});
        QCOMPARE(plan.decoder, ImageDisplayPlan::Decoder::BiColor);
        QCOMPARE(plan.hover, ImageDisplayPlan::Hover::BiColorRaw);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto channel = ((x & 1) == 0) == redFirst ? QStringLiteral("R") : QStringLiteral("B");
                const auto green = original(y, x, true);
                const auto other = original(y, x, false);
                const auto measuredGreen = GraphicsCpu::sampleAnalysisPixel(source, x, y,
                    GraphicsCpu::AnalysisPixelChannel::Green);
                const auto measuredOther = GraphicsCpu::sampleAnalysisPixel(source, x, y,
                    GraphicsCpu::AnalysisPixelChannel::RedOrBlue);
                QVERIFY(measuredGreen && measuredOther);
                QCOMPARE(*measuredGreen, static_cast<double>(green));
                QCOMPARE(*measuredOther, static_cast<double>(other));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(source, plan, QPoint(x, y)),
                         QStringLiteral("G %1\n%2 %3").arg(green).arg(channel).arg(other));
                QCOMPARE(ImageHoverSampler::nativeHoverText(source, plan, QPoint(x, y)),
                         QStringLiteral("X%1 Y%2 | Raw G %3 %4 %5").arg(x).arg(y).arg(green).arg(channel).arg(other));
            }
    }

    void fullDepthRgbReadoutSeparatesIdenticalDisplayColors_data()
    {
        QTest::addColumn<Format>("format");
        QTest::addColumn<GraphicsImagePacking>("alignment");
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("bgr");
        QTest::addColumn<bool>("alpha");
        QTest::addColumn<bool>("padding");
        using A = GraphicsImagePacking;
        struct Case { const char* name; Format format; int bits; bool bgr; bool alpha; bool padding = false; };
        for (const auto& fixture : {
                 Case{"rgb10", Format::RGB10, 10, false, false},
                 Case{"bgr10", Format::BGR10, 10, true, false},
                 Case{"rgb12", Format::RGB12, 12, false, false},
                 Case{"bgr12", Format::BGR12, 12, true, false},
                 Case{"rgb14", Format::RGB14, 14, false, false},
                 Case{"bgr14", Format::BGR14, 14, true, false},
                 Case{"rgba10", Format::RGBA10, 10, false, true},
                 Case{"bgra10", Format::BGRA10, 10, true, true},
                 Case{"rgba12", Format::RGBA12, 12, false, true},
                 Case{"bgra12", Format::BGRA12, 12, true, true},
                 Case{"rgba14", Format::RGBA14, 14, false, true},
                 Case{"bgra14", Format::BGRA14, 14, true, true},
                 Case{"rgb16", Format::RGB48, 16, false, false},
                 Case{"bgr16", Format::BGR48, 16, true, false},
                 Case{"rgba16", Format::RGBA64, 16, false, true},
                 Case{"bgra16", Format::BGRA64, 16, true, true},
                 Case{"rgbx10", Format::RGBX10, 10, false, false, true},
                 Case{"rgbx12", Format::RGBX12, 12, false, false, true},
                 Case{"rgbx14", Format::RGBX14, 14, false, false, true},
                 Case{"rgbx16", Format::RGBX64, 16, false, false, true}})
        {
            for (const A alignment : {A::Packed, A::LowBits, A::HighBits})
            {
                if (fixture.bits == 16 && alignment != A::Packed) continue;
                const auto name = alignment == A::Packed ? "packed" : alignment == A::LowBits ? "lsb" : "msb";
                QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(QString::fromLatin1(fixture.name), QString::fromLatin1(name))))
                    << fixture.format << alignment << fixture.bits << fixture.bgr << fixture.alpha << fixture.padding;
            }
        }
    }

    void fullDepthRgbReadoutSeparatesIdenticalDisplayColors()
    {
        QFETCH(Format, format);
        QFETCH(GraphicsImagePacking, alignment);
        QFETCH(int, bits);
        QFETCH(bool, bgr);
        QFETCH(bool, alpha);
        QFETCH(bool, padding);
        constexpr int width = 3, height = 2;
        const int components = alpha || padding ? 4 : 3;
        const int storedBits = alignment == GraphicsImagePacking::Packed ? bits : 16;
        const int active = (width * components * storedBits + 7) / 8;
        GraphicsImage source;
        source.width = width; source.height = height; source.stride = active + 4;
        source.pixelFormat = format; source.packing = alignment;
        GraphicsFrameAssembler assembler;
        auto region = assembler.reserve<std::uint8_t>(source.stride * height, 4U).value();

        // Adjacent source codes deliberately land in the same displayed 8-bit
        // code, while color ordering, rows and alpha all remain distinct.
        const auto original = [&](const int y, const int x, const int channel) {
            const unsigned base = 1U << (bits - 1);
            const unsigned values[] = {base, base / 2U, base / 4U, base + base / 4U};
            return values[channel] + static_cast<unsigned>(y * (1 << (bits - 8)) + x);
        };
        for (int y = 0; y < height; ++y)
        {
            auto* row = region.data() + y * source.stride;
            std::fill(row, row + active, std::uint8_t{0});
            std::fill(row + active, row + source.stride, std::uint8_t{0xA5});
            for (int x = 0; x < width; ++x)
                for (int component = 0; component < components; ++component)
                {
                    const int logical = bgr && (component == 0 || component == 2) ? 2 - component : component;
                    unsigned code = padding && component == 3 ? 0U : original(y, x, logical);
                    if (alignment == GraphicsImagePacking::HighBits) code <<= 16 - bits;
                    const int firstBit = (x * components + component) * storedBits;
                    for (int b = 0; b < storedBits; ++b)
                        if ((code & (1U << b)) != 0U)
                            row[(firstBit + b) / 8] |= static_cast<std::uint8_t>(1U << ((firstBit + b) % 8));
                }
        }
        source.pixels = assembler.seal(std::move(region));
        QVERIFY(source.isValid());
        const auto plan = resolve(source, {});
        QImage buffer;
        const QImage display = convertGraphicsImageToQImage(source, buffer, {}, 1);
        QCOMPARE(display.size(), QSize(width, height));
        for (int y = 0; y < height; ++y)
            QCOMPARE(display.pixelColor(0, y), display.pixelColor(1, y));

        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto r = original(y, x, 0), g = original(y, x, 1), b = original(y, x, 2);
                QString hover = QStringLiteral("X%1 Y%2 | RGB %3 %4 %5").arg(x).arg(y).arg(r).arg(g).arg(b);
                QString label = QStringLiteral("R %1\nG %2\nB %3").arg(r).arg(g).arg(b);
                if (padding)
                {
                    QCOMPARE(display.pixelColor(x, y).alpha(), 255);
                    QVERIFY(!GraphicsCpu::sampleAnalysisPixel(source, x, y, GraphicsCpu::AnalysisPixelChannel::Alpha));
                }
                if (alpha)
                {
                    const auto a = original(y, x, 3);
                    hover += QStringLiteral(" | A %1").arg(a);
                    label += QStringLiteral("\nA %1").arg(a);
                }
                const auto actualHover = ImageHoverSampler::nativeHoverText(source, plan, QPoint(x, y));
                const auto actualLabel = ImageHoverSampler::nativePixelValueText(source, plan, QPoint(x, y));
                const auto diagnostic = QStringLiteral("hover {%1}, expected {%2}; label {%3}, expected {%4}")
                    .arg(actualHover, hover, actualLabel, label);
                QVERIFY2(actualHover == hover && actualLabel == label, qPrintable(diagnostic));
            }
    }

    void qimageMonoWindowRasterIdentity()
    {
        QImage source(15, 7, QImage::Format_Grayscale16);
        for (int y = 0; y < source.height(); ++y)
        {
            auto* row = reinterpret_cast<quint16*>(source.scanLine(y));
            for (int x = 0; x < source.width(); ++x)
                row[x] = static_cast<quint16>(x * 311 + y * 2941 + x * y * 719);
        }
        ImageDisplayTransform transform;
        transform.setSourceImage(source);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (const ImageColorView view : {
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 8, 8},
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 5, 3},
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 1, 0}})
        {
            transform.setView(view);
            const auto display = transform.displayImage();
            QCOMPARE(display.format(), QImage::Format_Grayscale8);
            addRaster(hash, display);
        }
        QCOMPARE(hash.result().toHex(), QByteArray("556d50b887d60910436656679a591e26796f5d6dd4196316c95e1a57bb033e05"));
    }

    void lowBitMonoInWideStorageUsesEntireDisplayWindow_data()
    {
        QTest::addColumn<quint8>("declaredBits");
        QTest::addColumn<int>("displayCode");
        QTest::newRow("8-bits") << quint8{8} << 23;
        QTest::newRow("5-bits") << quint8{5} << 184;
    }

    void lowBitMonoInWideStorageUsesEntireDisplayWindow()
    {
        QFETCH(quint8, declaredBits);
        QFETCH(int, displayCode);
        const auto check = [&](const QImage& display, const ImageColorView& view) {
            QCOMPARE(view.monoSourceBits, declaredBits);
            QCOMPARE(view.monoWindowBits, declaredBits);
            QCOMPARE(view.monoShift, 0U);
            QCOMPARE(display.format(), QImage::Format_Grayscale8);
            QCOMPARE(int(display.constScanLine(0)[0]), displayCode);
        };
        const ImageColorView narrowWindow{ColorLayerModel::Mono, 0, declaredBits, 1, 3};

        GraphicsFrameAssembler builder;
        auto region = builder.reserve<std::uint8_t>(4).value();
        constexpr std::uint8_t codes[]{23, 0, 0, 0};
        std::memcpy(region.data(), codes, sizeof codes);
        GraphicsImage source;
        source.pixels = builder.seal(std::move(region));
        source.width = 2;
        source.height = 1;
        source.declaredMonoSourceBits = declaredBits;
        QImage buffer;
        ImageDisplayTransform transform;
        for (const auto format : {Format::Mono16, Format::Mono12})
        {
            source.pixelFormat = format;
            source.stride = format == Format::Mono16 ? 4 : 3;
            QVERIFY(source.isValid());
            const Plan plan = resolve(source, narrowWindow);
            QCOMPARE(plan.stage, Stage::MonoWindow);
            transform.setNativeSourceImage(source, plan, buffer, {}, 1);
            check(transform.displayImage(), transform.view());
            if (format == Format::Mono12)
                check(convertNativeTile(source, plan, QRect(0, 0, 2, 1), {}, narrowWindow, 1), plan.view);
        }

        QImage raster(2, 1, QImage::Format_Grayscale16);
        auto* row = reinterpret_cast<quint16*>(raster.scanLine(0));
        row[0] = 23;
        row[1] = 0;
        transform.setSourceImage(raster, declaredBits);
        transform.setView(narrowWindow);
        check(transform.displayImage(), transform.view());
    }

    void nativePlan_data() { addNativeRows(); }

    void nativePlan()
    {
        QFETCH(int, formatCode);
        const auto format = static_cast<Format>(formatCode);
        const auto source = makeSource(format);
        const auto& expected = kNativePlans[formatCode];
        const auto& info = graphicsImagePixelFormatInfo(format);
        const Plan plan = resolve(source, {});

        QCOMPARE(plan.decoder, expected.decoder);
        QCOMPARE(plan.sampleFormat, expected.sample);
        const bool monoWindow = expected.sample == QImage::Format_Grayscale16;
        QCOMPARE(plan.stage, monoWindow ? Stage::MonoWindow : Stage::None);
        QCOMPARE(plan.displayFormat, monoWindow ? QImage::Format_Grayscale8 : expected.sample);
        QCOMPARE(plan.monoSourceBits, expected.monoBits);
        QCOMPARE(plan.hover, expected.hover);
        compareProfile(plan.profile, expected.profile);
        const bool sourceView = expected.decoder == Decoder::SourceView;
        const bool tileSupported = !sourceView && expected.decoder != Decoder::None
            && expected.decoder != Decoder::Jpeg;
        QCOMPARE(plan.directView, sourceView || expected.decoder == Decoder::Rgba32View);
        QCOMPARE(plan.tile.componentBits, tileSupported ? int(info.componentBits) : 0);
        QCOMPARE(plan.tile.componentCount, tileSupported ? int(info.componentCount) : 0);
        QCOMPARE(plan.tile.phaseSensitive, expected.decoder == Decoder::Bayer || expected.decoder == Decoder::BiColor);
        QCOMPARE(plan.tile.ycbcr422, expected.decoder == Decoder::YCbCr422);
        QCOMPARE(plan.tileAlignment, expected.alignment);
        QCOMPARE(plan.tile.storedBitsPerPixel, tileSupported ? info.packedBitsPerPixel() : 0);
    }

    void bgrx32PreservesOpaqueColorWithoutAlpha()
    {
        // Native BGRX may carry any non-sample X byte; the separate standard
        // PFNC BGR8a32 alias fixture uses its required zero alignment bytes.
        constexpr std::array<std::uint8_t,12> bytes{32,64,192,0,168,110,12,199,0xA1,0xA2,0xA3,0xA4};
        GraphicsFrameAssembler builder;
        auto region = builder.reserve<std::uint8_t>(bytes.size()).value();
        std::copy(bytes.begin(),bytes.end(),region.data());
        GraphicsImage image;
        image.width=2; image.height=1; image.stride=12;
        image.pixelFormat=Format::BGRX32;
        image.pixels=builder.seal(std::move(region));
        const auto plan=resolve(image,{});
        QImage buffer;
        const auto rgb=convertGraphicsImageToQImage(image,plan,buffer,{},1);
        QCOMPARE(rgb.pixelColor(0,0),QColor(192,64,32,255));
        QCOMPARE(rgb.pixelColor(1,0),QColor(12,110,168,255));
        using C=GraphicsCpu::AnalysisPixelChannel;
        QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,0,0,C::Red)==192);
        QVERIFY(GraphicsCpu::sampleAnalysisPixel(image,1,0,C::Blue)==168);
        QVERIFY(!GraphicsCpu::sampleAnalysisPixel(image,0,0,C::Alpha));
        QVERIFY(!GraphicsCpu::sampleAnalysisPixel(image,1,0,C::Alpha));
        QCOMPARE(ImageHoverSampler::nativeHoverText(image,plan,QPoint(1,0)),
            QStringLiteral("X1 Y0 | RGB 12 110 168"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(image,plan,QPoint(1,0)),
            QStringLiteral("R 12\nG 110\nB 168"));
        const auto sampled=convertNativeTile(image,plan,QRect(1,0,1,1),QSize(1,1),{},1);
        QCOMPARE(sampled.pixelColor(0,0),QColor(12,110,168,255));

        // Same complete bytes interpreted as actual BGRA preserve the
        // independently measured alpha; an X type is a deliberate choice.
        auto actualAlpha=image;
        actualAlpha.pixelFormat=Format::BGRA32;
        QImage alphaBuffer;
        const auto alpha=convertGraphicsImageToQImage(actualAlpha,alphaBuffer,{},1);
        QCOMPARE(alpha.pixelColor(0,0),QColor(192,64,32,0));
        QCOMPARE(alpha.pixelColor(1,0),QColor(12,110,168,199));
        QVERIFY(GraphicsCpu::sampleAnalysisPixel(actualAlpha,1,0,C::Alpha)==199.0);
        auto rgba=image;
        rgba.pixelFormat=Format::RGBA32;
        QImage rgbaBuffer;
        const auto trueRgba=convertGraphicsImageToQImage(rgba,rgbaBuffer,{},1);
        QCOMPARE(trueRgba.pixelColor(0,0),QColor(32,64,192,0));
        QCOMPARE(trueRgba.pixelColor(1,0),QColor(168,110,12,199));
        QImage background(2,1,QImage::Format_RGB32);
        background.fill(QColor(41,42,43));
        {
            QPainter painter(&background);
            painter.drawImage(0,0,alpha);
        }
        QCOMPARE(background.pixelColor(0,0),QColor(41,42,43));
        {
            QPainter painter(&background);
            painter.drawImage(0,0,rgb);
        }
        QCOMPARE(background.pixelColor(0,0),QColor(192,64,32));
        QCOMPARE(background.pixelColor(1,0),QColor(12,110,168));
        QVERIFY(std::equal(bytes.begin(),bytes.end(),image.pixels.begin()));
    }

    void rgba32AndRgbMasks()
    {
        const auto source = makeSource(Format::RGBA32);
        QCOMPARE(resolve(source, {}).decoder, Decoder::Rgba32View);
        QVERIFY(resolve(source, {}).directView);
        const Plan sampled = resolve(source, {}, QSize(8, 5));
        QCOMPARE(sampled.decoder, Decoder::InterleavedRgb);
        QVERIFY(!sampled.directView);
        const ImageColorView redOnly{ColorLayerModel::RGB, 1U};
        const Plan masked = resolve(source, redOnly);
        QCOMPARE(masked.decoder, Decoder::InterleavedRgb);
        QCOMPARE(masked.stage, Stage::RgbMask);
        QCOMPARE(masked.displayFormat, QImage::Format_RGBA8888);
        QVERIFY(!masked.directView);

        const Plan unalignedStride = resolve(makeSource(Format::RGBA32, 1), {});
        QCOMPARE(unalignedStride.decoder, Decoder::InterleavedRgb);
        QVERIFY(!unalignedStride.directView);
        auto unalignedData = makeSource(Format::RGBA32, 4);
        unalignedData.pixels = unalignedData.pixels.subspan(1, unalignedData.pixels.size() - 1);
        --unalignedData.height; // Keep the final advertised row backed by storage.
        QVERIFY(unalignedData.isValid());
        const Plan unaligned = resolve(unalignedData, {});
        QCOMPARE(unaligned.decoder, Decoder::InterleavedRgb);
        QVERIFY(!unaligned.directView);

        for (const auto format : {Format::BGR24, Format::RGBX32, Format::BGRX32, Format::BGR48, Format::BayerRG8,
                                  Format::YCbCr422_8, Format::RGBA32, Format::BGRA32})
        {
            const auto image = makeSource(format);
            const Plan viewPlan = resolve(image, redOnly);
            QVERIFY(viewPlan.profile == nullptr);
            QImage buffer;
            const QImage sample = convertGraphicsImageToQImage(image, buffer, {}, 1);
            QVERIFY(!sample.isNull());
            ImageDisplayTransform transform;
            transform.setSourceImage(sample, viewPlan);
            const QImage displayed = transform.displayImage();
            QCOMPARE(displayed.format(), viewPlan.displayFormat);
            for (int y = 0; y < sample.height(); ++y)
            {
                for (int x = 0; x < sample.width(); ++x)
                {
                    const QColor pixel = sample.pixelColor(x, y);
                    QCOMPARE(displayed.pixelColor(x, y), QColor(pixel.red(), 0, 0, pixel.alpha()));
                }
            }
        }
    }

    void nativeMonoAndProfile()
    {
        ImageColorView window{ColorLayerModel::Mono, 0U, 12U, 8U, 4U};
        auto packed = makeSource(Format::Mono12);
        compareProfile(resolve(packed, window).profile, &ImageRenderingPolicy::kMono12Packed);
        window.monoWindowBits = 7;
        QVERIFY(resolve(packed, window).profile == nullptr);
        window.monoWindowBits = 8;
        packed.declaredMonoSourceBits = 10;
        QCOMPARE(resolve(packed, window).monoSourceBits, 10U);
        packed = makeSource(Format::Mono12, 8);
        packed.packing = GraphicsImagePacking::LowBits;
        const Plan wordMono = resolve(packed, window);
        QCOMPARE(wordMono.tile.storedBitsPerPixel, 16);
        QCOMPARE(wordMono.tileAlignment, 1);
        QVERIFY(wordMono.profile == nullptr);
        auto bayer = makeSource(Format::BayerRG10, 12);
        bayer.packing = GraphicsImagePacking::HighBits;
        const Plan wordBayer = resolve(bayer, {});
        QCOMPARE(wordBayer.tile.storedBitsPerPixel, 16);
        QCOMPARE(wordBayer.tileAlignment, 2);
        QVERIFY(wordBayer.tile.phaseSensitive);

        auto mono16 = makeSource(Format::Mono16);
        mono16.declaredMonoSourceBits = 12;
        const Plan declared = resolve(mono16, {});
        QCOMPARE(declared.monoSourceBits, 12U);
        QCOMPARE(declared.declaredMonoStatusBits, 12U);
        QCOMPARE(declared.view.monoShift, 4U);
        QCOMPARE(declared.stage, Stage::MonoWindow);
        mono16.declaredMonoSourceBits = 8;
        const Plan lowBit = resolve(mono16, {});
        QCOMPARE(lowBit.stage, Stage::MonoWindow);
        QCOMPARE(lowBit.displayFormat, QImage::Format_Grayscale8);
        QCOMPARE(lowBit.view.monoWindowBits, 8U);
        QCOMPARE(lowBit.view.monoShift, 0U);

        auto wide = makeSource(Format::Mono32);
        wide.declaredMonoSourceBits = 24;
        QCOMPARE(resolve(wide, {}).monoSourceBits, 8U);
        QCOMPARE(resolve(wide, {}).declaredMonoStatusBits, 24U);
        wide.pixelFormat = Format::Mono32Signed;
        QCOMPARE(resolve(wide, {}).declaredMonoStatusBits, 0U);
    }

    void qimageAndRangePlans()
    {
        const ImageColorView redOnly{ColorLayerModel::RGB, 1U};
        const auto gray8 = resolve(QImage(4, 2, QImage::Format_Grayscale8), 12, redOnly);
        QCOMPARE(gray8.decoder, Decoder::QImageSource);
        QCOMPARE(gray8.model, ColorLayerModel::Mono);
        QCOMPARE(gray8.monoSourceBits, 8U);
        QCOMPARE(gray8.stage, Stage::None);
        QCOMPARE(gray8.displayFormat, QImage::Format_Grayscale8);
        for (const quint8 bits : {10, 12, 16})
        {
            const auto plan = resolve(QImage(4, 2, QImage::Format_Grayscale16), bits, {});
            QCOMPARE(plan.model, ColorLayerModel::Mono);
            QCOMPARE(plan.stage, Stage::MonoWindow);
            QCOMPARE(plan.displayFormat, QImage::Format_Grayscale8);
            QCOMPARE(plan.monoSourceBits, bits);
            QCOMPARE(plan.view.monoShift, bits - 8);
        }
        for (const auto format : {QImage::Format_RGB888, QImage::Format_BGR888, QImage::Format_RGBA8888,
                                  QImage::Format_ARGB32, QImage::Format_Indexed8})
        {
            const QImage source(4, 2, format);
            const auto unmasked = resolve(source, 0, {});
            const auto masked = resolve(source, 0, redOnly);
            QCOMPARE(unmasked.model, ColorLayerModel::RGB);
            QCOMPARE(unmasked.stage, Stage::None);
            QCOMPARE(unmasked.displayFormat, format);
            QCOMPARE(masked.model, ColorLayerModel::RGB);
            const bool layer = format == QImage::Format_ARGB32 || format == QImage::Format_Indexed8;
            QCOMPARE(masked.stage, layer ? Stage::ColorLayer : Stage::RgbMask);
            QCOMPARE(masked.displayFormat, layer ? QImage::Format_ARGB32 : format);
        }
        const Plan range = resolveRange(redOnly);
        QCOMPARE(range.decoder, Decoder::Range);
        QCOMPARE(range.hover, Hover::Range);
        QCOMPARE(range.model, ColorLayerModel::RGB);
        QCOMPARE(range.stage, Stage::RgbMask);
        QCOMPARE(range.displayFormat, QImage::Format_RGB888);
    }

};

QTEST_GUILESS_MAIN(ImageDisplayPlanTests)
#include "ImageDisplayPlanTests.moc"
