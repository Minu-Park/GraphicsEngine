#include "GraphicsImageFixture.h"
#include "engine/GraphicsFrameInternals.h"
#include "data/GraphicsCpuProcessing.h"
#include "engine/backends/ImageChannelConversion.h"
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
using namespace NativeImageConversion;
using namespace ImageDisplayPlan;
using Role = GraphicsChannelRole;
using Order = ImageSampleOrder;

SampleArrangement slotArrangement(const std::initializer_list<Role> roles, const unsigned bits,
                        const unsigned slotBits = 0U, const bool highBits = false,
                        const unsigned columns = 1U)
{
    SampleArrangement arrangement;
    arrangement.slotRoles.assign(roles.begin(), roles.end());
    arrangement.bits = bits;
    arrangement.slotBits = slotBits;
    arrangement.highBits = highBits;
    arrangement.columns = columns;
    return arrangement;
}

SampleArrangement mosaicSlot(const unsigned bits, const unsigned slotBits, const bool highBits,
                             const std::initializer_list<Role> colors)
{
    SampleArrangement arrangement = slotArrangement({Role::Mosaic}, bits, slotBits, highBits);
    GraphicsMosaicPattern pattern;
    pattern.columns = pattern.rows = 2U;
    pattern.colors.assign(colors.begin(), colors.end());
    arrangement.mosaic = pattern;
    return arrangement;
}

struct FormatCase
{
    std::string name;
    GraphicsPixelFormat format = GraphicsPixelFormat::Unknown;
    std::optional<SampleArrangement> arrangement;
    int bits = 0;
    int count = 0;
    bool invalid = false;
    bool opaque = false;
    bool jpeg = false;
};

FormatCase standardCase(const GraphicsPixelFormat format, const int bits, const int count)
{
    const auto* const registered = graphics_frame_detail::registeredFormat(format);
    FormatCase result;
    result.name = registered != nullptr ? std::string(registered->name) : std::string("Unknown");
    result.format = format;
    result.bits = bits;
    result.count = count;
    return result;
}

FormatCase arrangedCase(const char* const name, const SampleArrangement& arrangement, const int bits, const int count)
{
    FormatCase result;
    result.name = name;
    result.arrangement = arrangement;
    result.bits = bits;
    result.count = count;
    return result;
}

constexpr std::size_t kNativeFormatCount = 72U;

const std::vector<FormatCase>& nativeFormats()
{
    static const std::vector<FormatCase> formats = {
        [] { FormatCase f; f.name = "Unknown"; f.invalid = true; return f; }(),
        standardCase(GraphicsPixelFormat::Mono8, 8, 1),
        standardCase(GraphicsPixelFormat::Mono10p, 10, 1),
        standardCase(GraphicsPixelFormat::Mono12p, 12, 1),
        standardCase(GraphicsPixelFormat::Mono14p, 14, 1),
        standardCase(GraphicsPixelFormat::Mono16, 16, 1),
        standardCase(GraphicsPixelFormat::Mono32, 32, 1),
        standardCase(GraphicsPixelFormat::Mono1p, 1, 1),
        standardCase(GraphicsPixelFormat::RGB8, 8, 3),
        standardCase(GraphicsPixelFormat::BGR8, 8, 3),
        standardCase(GraphicsPixelFormat::YCbCr422_8, 8, 2),
        standardCase(GraphicsPixelFormat::YCbCr422_8_CbYCrY, 8, 2),
        standardCase(GraphicsPixelFormat::RGBa8, 8, 4),
        standardCase(GraphicsPixelFormat::RGB16, 16, 3),
        standardCase(GraphicsPixelFormat::BGR16, 16, 3),
        standardCase(GraphicsPixelFormat::RGB10p, 10, 3),
        standardCase(GraphicsPixelFormat::RGB12p, 12, 3),
        arrangedCase("RGB14 packed", slotArrangement({Role::Red, Role::Green, Role::Blue}, 14), 14, 3),
        standardCase(GraphicsPixelFormat::BGR10p, 10, 3),
        standardCase(GraphicsPixelFormat::BGR12p, 12, 3),
        arrangedCase("BGR14 packed", slotArrangement({Role::Blue, Role::Green, Role::Red}, 14), 14, 3),
        standardCase(GraphicsPixelFormat::RGBa10p, 10, 4),
        standardCase(GraphicsPixelFormat::RGBa12p, 12, 4),
        arrangedCase("RGBa14 packed", slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Alpha}, 14), 14, 4),
        standardCase(GraphicsPixelFormat::RGBa16, 16, 4),
        standardCase(GraphicsPixelFormat::BGRa8, 8, 4),
        standardCase(GraphicsPixelFormat::BGRa10p, 10, 4),
        standardCase(GraphicsPixelFormat::BGRa12p, 12, 4),
        arrangedCase("BGRa14 packed", slotArrangement({Role::Blue, Role::Green, Role::Red, Role::Alpha}, 14), 14, 4),
        standardCase(GraphicsPixelFormat::BGRa16, 16, 4),
        arrangedCase("RGBX8", slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, 8), 8, 4),
        arrangedCase("RGBX10 packed", slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, 10), 10, 4),
        arrangedCase("RGBX12 packed", slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, 12), 12, 4),
        arrangedCase("RGBX14 packed", slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, 14), 14, 4),
        arrangedCase("RGBX16", slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, 16, 16), 16, 4),
        standardCase(GraphicsPixelFormat::BayerGR8, 8, 1),
        standardCase(GraphicsPixelFormat::BayerGR10p, 10, 1),
        standardCase(GraphicsPixelFormat::BayerGR12p, 12, 1),
        standardCase(GraphicsPixelFormat::BayerGR14p, 14, 1),
        standardCase(GraphicsPixelFormat::BayerGR16, 16, 1),
        standardCase(GraphicsPixelFormat::BayerRG8, 8, 1),
        standardCase(GraphicsPixelFormat::BayerRG10p, 10, 1),
        standardCase(GraphicsPixelFormat::BayerRG12p, 12, 1),
        standardCase(GraphicsPixelFormat::BayerRG14p, 14, 1),
        standardCase(GraphicsPixelFormat::BayerRG16, 16, 1),
        standardCase(GraphicsPixelFormat::BayerGB8, 8, 1),
        standardCase(GraphicsPixelFormat::BayerGB10p, 10, 1),
        standardCase(GraphicsPixelFormat::BayerGB12p, 12, 1),
        standardCase(GraphicsPixelFormat::BayerGB14p, 14, 1),
        standardCase(GraphicsPixelFormat::BayerGB16, 16, 1),
        standardCase(GraphicsPixelFormat::BayerBG8, 8, 1),
        standardCase(GraphicsPixelFormat::BayerBG10p, 10, 1),
        standardCase(GraphicsPixelFormat::BayerBG12p, 12, 1),
        standardCase(GraphicsPixelFormat::BayerBG14p, 14, 1),
        standardCase(GraphicsPixelFormat::BayerBG16, 16, 1),
        standardCase(GraphicsPixelFormat::BiColorRGBG8, 8, 2),
        standardCase(GraphicsPixelFormat::BiColorRGBG10p, 10, 2),
        standardCase(GraphicsPixelFormat::BiColorRGBG12p, 12, 2),
        arrangedCase("BiColorGRGB8", slotArrangement({Role::Green, Role::Red, Role::Green, Role::Blue}, 8, 0, false, 2), 8, 2),
        arrangedCase("BiColorGRGB10 packed", slotArrangement({Role::Green, Role::Red, Role::Green, Role::Blue}, 10, 0, false, 2), 10, 2),
        arrangedCase("BiColorGRGB12 packed", slotArrangement({Role::Green, Role::Red, Role::Green, Role::Blue}, 12, 0, false, 2), 12, 2),
        standardCase(GraphicsPixelFormat::BiColorBGRG8, 8, 2),
        standardCase(GraphicsPixelFormat::BiColorBGRG10p, 10, 2),
        standardCase(GraphicsPixelFormat::BiColorBGRG12p, 12, 2),
        arrangedCase("BiColorGBGR8", slotArrangement({Role::Green, Role::Blue, Role::Green, Role::Red}, 8, 0, false, 2), 8, 2),
        arrangedCase("BiColorGBGR10 packed", slotArrangement({Role::Green, Role::Blue, Role::Green, Role::Red}, 10, 0, false, 2), 10, 2),
        arrangedCase("BiColorGBGR12 packed", slotArrangement({Role::Green, Role::Blue, Role::Green, Role::Red}, 12, 0, false, 2), 12, 2),
        [] { FormatCase f; f.name = "Raw"; f.opaque = true; return f; }(),
        [] { FormatCase f; f.name = "JPEG"; f.jpeg = true; return f; }(),
        standardCase(GraphicsPixelFormat::Data32s, 32, 1),
        standardCase(GraphicsPixelFormat::Mono32f, 32, 1),
        arrangedCase("BGRX8", slotArrangement({Role::Blue, Role::Green, Role::Red, Role::Unknown}, 8), 8, 4),
    };
    return formats;
}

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
static_assert(std::size(kNativeRasterHashes) == kNativeFormatCount);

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
static_assert(std::size(kNativePlans) == kNativeFormatCount);

void addNativeRows()
{
    QCOMPARE(nativeFormats().size(), kNativeFormatCount);
    QTest::addColumn<int>("formatCode");
    for (std::size_t index = 0U; index < nativeFormats().size(); ++index)
        QTest::newRow(nativeFormats()[index].name.c_str()) << static_cast<int>(index);
}

ImageSamples makeWrittenSource(const GraphicsPixelFormat format, const std::optional<SampleArrangement>& arrangement,
                              const int logicalBits, const int count, const int rowPadding = 0)
{
    ImageSamples source;
    source.width = 16;
    source.height = 10;
    source.format = format;
    source.arrangement = arrangement;
    const int totalBits = logicalBits * count;
    source.stride = (totalBits >= 8 ? source.width * std::max(8, totalBits) / 8 : source.width / 8) + rowPadding;
    source.bytes.resize(static_cast<std::size_t>(source.stride * source.height));
    for (int y = 0; y < source.height; ++y)
    {
        auto* row = source.bytes.data() + static_cast<std::size_t>(y) * source.stride;
        for (int x = 0; x < source.stride; ++x)
            row[x] = static_cast<std::uint8_t>(x * 71 + y * 29 + x * y * 11 + 17);
        if (format == GraphicsPixelFormat::Mono32f)
        {
            for (int x = 0; x < source.width; ++x)
            {
                const float value = static_cast<float>(x * x - 13 * y) * 0.5F;
                std::memcpy(row + x * sizeof(value), &value, sizeof(value));
            }
        }
    }
    return source;
}

ImageSamples makeSource(const FormatCase& format, const int rowPadding = 0)
{
    return makeWrittenSource(format.format, format.arrangement, format.bits, format.count, rowPadding);
}

ImageSamples makeBasicSource(const GraphicsPixelFormat format, const int bits, const int count,
                             const int rowPadding = 0)
{
    return makeSource(standardCase(format, bits, count), rowPadding);
}

ImageSamples makeArrangedSource(const int width, const int height, const SampleArrangement& arrangement,
                                std::vector<std::uint8_t> bytes, const int stride)
{
    ImageSamples source;
    source.width = width;
    source.height = height;
    source.arrangement = arrangement;
    source.bytes = std::move(bytes);
    source.stride = stride;
    return source;
}

GraphicsImageReader publishedReader(const ImageSamples& source)
{
    return GraphicsImageReader(publishedImage(source));
}

GraphicsImageHandle makeSpecialSource(const FormatCase& format)
{
    if (format.invalid) return {};
    if (format.opaque)
    {
        const int stride = 16;
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(stride * 10));
        for (int y = 0; y < 10; ++y)
            for (int x = 0; x < stride; ++x)
                bytes[static_cast<std::size_t>(y * stride + x)] =
                    static_cast<std::uint8_t>(x * 71 + y * 29 + x * y * 11 + 17);
        GraphicsSampleComponentLayout layout;
        layout.extent = GraphicsSampleExtent{16U, 10U};
        layout.parts.resize(1U);
        auto& part = layout.parts.front();
        part.kind = GraphicsSampleStorageKind::Opaque;
        part.extent = layout.extent;
        GraphicsChannel channel;
        channel.role = Role::Mono;
        channel.type = GraphicsSampleType::Unsigned;
        channel.bits = 8U;
        layout.channels.push_back(channel);
        GraphicsFrameBuilder builder;
        const auto source = builder.addSourceComponent("original", layout, {{bytes.data(), bytes.size()}});
        builder.addImage("image", source);
        const auto frame = builder.publish();
        return frame ? imageHandle(frame.value(), 0U) : GraphicsImageHandle();
    }
    if (format.jpeg)
    {
        QImage input(16, 10, QImage::Format_Grayscale8);
        input.fill(128);
        QByteArray bytes;
        QBuffer device(&bytes);
        if (!device.open(QIODevice::WriteOnly) || !input.save(&device, "JPEG")) return {};
        GraphicsSampleComponentLayout layout;
        layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::GenTLPayloadType, 5U, std::nullopt, {}};
        layout.extent = GraphicsSampleExtent{16U, 10U};
        layout.parts.resize(1U);
        auto& part = layout.parts.front();
        part.kind = GraphicsSampleStorageKind::Encoded;
        part.extent = layout.extent;
        GraphicsFrameBuilder builder;
        const auto source = builder.addSourceComponent(
            "jpeg-original", layout, {{bytes.constData(), static_cast<std::size_t>(bytes.size())}});
        builder.addImage("image", source);
        const auto frame = builder.publish();
        return frame ? imageHandle(frame.value(), 0U) : GraphicsImageHandle();
    }
    return publishedImage(makeSource(format));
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

    enum class MonoVariant
    {
        Packed10,
        Packed12,
        Packed14,
        Low10,
        High10,
        Low12,
        High12,
        Packed12Declared10,
        Mono16Declared12
    };

    ImageSamples makeMonoWindowSource(const MonoVariant variant, const int padding)
    {
        switch (variant)
        {
        case MonoVariant::Packed10: return makeBasicSource(GraphicsPixelFormat::Mono10p, 10, 1, padding);
        case MonoVariant::Packed12: return makeBasicSource(GraphicsPixelFormat::Mono12p, 12, 1, padding);
        case MonoVariant::Packed14: return makeBasicSource(GraphicsPixelFormat::Mono14p, 14, 1, padding);
        case MonoVariant::Low10: return makeWrittenSource(GraphicsPixelFormat::Mono10, std::nullopt, 10, 1, padding);
        case MonoVariant::High10:
            return makeWrittenSource(GraphicsPixelFormat::Unknown, slotArrangement({Role::Mono}, 10, 16, true), 10, 1, padding);
        case MonoVariant::Low12: return makeWrittenSource(GraphicsPixelFormat::Mono12, std::nullopt, 12, 1, padding);
        case MonoVariant::High12:
            return makeWrittenSource(GraphicsPixelFormat::Unknown, slotArrangement({Role::Mono}, 12, 16, true), 12, 1, padding);
        case MonoVariant::Packed12Declared10: return makeBasicSource(GraphicsPixelFormat::Mono12p, 12, 1, padding);
        case MonoVariant::Mono16Declared12: return makeBasicSource(GraphicsPixelFormat::Mono16, 16, 1, padding);
        }
        return {};
    }

    struct MonoLayout
    {
        GraphicsPixelFormat format = GraphicsPixelFormat::Unknown;
        std::optional<SampleArrangement> arrangement;
        int storedBits = 0;
    };

    MonoLayout monoLayout(const int bits, const Order order)
    {
        MonoLayout result;
        if (order == Order::Packed)
        {
            result.format = bits == 10 ? GraphicsPixelFormat::Mono10p
                : bits == 12 ? GraphicsPixelFormat::Mono12p : GraphicsPixelFormat::Mono14p;
            result.storedBits = bits;
        }
        else if (order == Order::LowBits)
        {
            result.format = bits == 10 ? GraphicsPixelFormat::Mono10
                : bits == 12 ? GraphicsPixelFormat::Mono12 : GraphicsPixelFormat::Mono14;
            result.storedBits = 16;
        }
        else if (order == Order::HighBits)
        {
            result.arrangement = slotArrangement({Role::Mono}, static_cast<unsigned>(bits), 16U, true);
            result.storedBits = 16;
        }
        else
        {
            result.format = bits == 10 ? GraphicsPixelFormat::Mono10Packed : GraphicsPixelFormat::Mono12Packed;
            result.storedBits = 12;
        }
        return result;
    }

    struct PixelLayout
    {
        GraphicsPixelFormat format = GraphicsPixelFormat::Unknown;
        std::optional<SampleArrangement> arrangement;
    };

    PixelLayout biColorLayout(const QString& pattern, const int bits, const Order order)
    {
        const unsigned slotBits = order == Order::Packed ? 0U : 16U;
        const bool highBits = order == Order::HighBits;
        if (pattern == QStringLiteral("rgbg") || pattern == QStringLiteral("bgrg"))
        {
            const bool bgr = pattern == QStringLiteral("bgrg");
            if (bits == 8 && order == Order::Packed)
                return {bgr ? GraphicsPixelFormat::BiColorBGRG8 : GraphicsPixelFormat::BiColorRGBG8, std::nullopt};
            if (order == Order::Packed)
                return {bgr ? (bits == 10 ? GraphicsPixelFormat::BiColorBGRG10p : GraphicsPixelFormat::BiColorBGRG12p)
                            : (bits == 10 ? GraphicsPixelFormat::BiColorRGBG10p : GraphicsPixelFormat::BiColorRGBG12p),
                        std::nullopt};
            if (order == Order::LowBits)
                return {bgr ? (bits == 10 ? GraphicsPixelFormat::BiColorBGRG10 : GraphicsPixelFormat::BiColorBGRG12)
                            : (bits == 10 ? GraphicsPixelFormat::BiColorRGBG10 : GraphicsPixelFormat::BiColorRGBG12),
                        std::nullopt};
        }
        const std::initializer_list<Role> roles = pattern == QStringLiteral("rgbg")
            ? std::initializer_list<Role>{Role::Red, Role::Green, Role::Blue, Role::Green}
            : pattern == QStringLiteral("grgb")
                ? std::initializer_list<Role>{Role::Green, Role::Red, Role::Green, Role::Blue}
                : pattern == QStringLiteral("bgrg")
                    ? std::initializer_list<Role>{Role::Blue, Role::Green, Role::Red, Role::Green}
                    : std::initializer_list<Role>{Role::Green, Role::Blue, Role::Green, Role::Red};
        return {GraphicsPixelFormat::Unknown,
                slotArrangement(roles, static_cast<unsigned>(bits), slotBits, highBits, 2U)};
    }

    ImageSamples makeBiColorSource(const QString& pattern, const int bits, const Order order,
                                   const int width, const int height)
    {
        const PixelLayout layout = biColorLayout(pattern, bits, order);
        const int storedBits = order == Order::Packed ? bits : 16;
        const int active = (width * 2 * storedBits + 7) / 8;
        ImageSamples source;
        source.width = width;
        source.height = height;
        source.stride = active + 4;
        source.format = layout.format;
        source.arrangement = layout.arrangement;
        source.bytes.assign(static_cast<std::size_t>(source.stride * height), 0U);
        const auto original = [&](const int y, const int x, const bool green) {
            return (1U << (bits - (green ? 1 : 2))) + static_cast<unsigned>(x + 3 * y);
        };
        const bool greenFirst = pattern == QStringLiteral("grgb") || pattern == QStringLiteral("gbgr");
        for (int y = 0; y < height; ++y)
        {
            auto* row = source.bytes.data() + static_cast<std::size_t>(y) * source.stride;
            std::fill(row, row + active, std::uint8_t{0});
            std::fill(row + active, row + source.stride, std::uint8_t{0xA5});
            for (int x = 0; x < width; ++x)
                for (int component = 0; component < 2; ++component)
                {
                    const bool green = (component == 0) == greenFirst;
                    auto code = original(y, x, green);
                    if (order == Order::HighBits) code <<= 16 - bits;
                    const int first = (x * 2 + component) * storedBits;
                    for (int bit = 0; bit < storedBits; ++bit)
                        if ((code & (1U << bit)) != 0U)
                            row[(first + bit) / 8] |= static_cast<std::uint8_t>(1U << ((first + bit) % 8));
                }
        }
        return source;
    }

    PixelLayout rgbLayout(const int bits, const bool bgr, const bool alpha, const bool padding, const Order order)
    {
        const std::initializer_list<Role> roles = alpha || padding
            ? (bgr ? std::initializer_list<Role>{Role::Blue, Role::Green, Role::Red, padding ? Role::Unknown : Role::Alpha}
                   : std::initializer_list<Role>{Role::Red, Role::Green, Role::Blue, padding ? Role::Unknown : Role::Alpha})
            : (bgr ? std::initializer_list<Role>{Role::Blue, Role::Green, Role::Red}
                   : std::initializer_list<Role>{Role::Red, Role::Green, Role::Blue});
        if (padding)
            return {GraphicsPixelFormat::Unknown,
                    slotArrangement(roles, static_cast<unsigned>(bits), order == Order::Packed ? 0U : 16U,
                          order == Order::HighBits)};
        if (bits == 16)
            return {(alpha ? (bgr ? GraphicsPixelFormat::BGRa16 : GraphicsPixelFormat::RGBa16)
                           : (bgr ? GraphicsPixelFormat::BGR16 : GraphicsPixelFormat::RGB16)), std::nullopt};
        if (bits == 14 && order == Order::Packed)
            return {GraphicsPixelFormat::Unknown, slotArrangement(roles, 14U)};
        if (order == Order::HighBits)
            return {GraphicsPixelFormat::Unknown, slotArrangement(roles, static_cast<unsigned>(bits), 16U, true)};
        if (order == Order::LowBits)
        {
            if (bits == 14)
                return {alpha ? (bgr ? GraphicsPixelFormat::BGRa14 : GraphicsPixelFormat::RGBa14)
                               : (bgr ? GraphicsPixelFormat::BGR14 : GraphicsPixelFormat::RGB14), std::nullopt};
            return {bits == 10
                        ? (alpha ? (bgr ? GraphicsPixelFormat::BGRa10 : GraphicsPixelFormat::RGBa10)
                                 : (bgr ? GraphicsPixelFormat::BGR10 : GraphicsPixelFormat::RGB10))
                        : (alpha ? (bgr ? GraphicsPixelFormat::BGRa12 : GraphicsPixelFormat::RGBa12)
                                 : (bgr ? GraphicsPixelFormat::BGR12 : GraphicsPixelFormat::RGB12)),
                    std::nullopt};
        }
        if (bits == 14)
            return {GraphicsPixelFormat::Unknown, slotArrangement(roles, 14U)};
        return {bits == 10
                    ? (alpha ? (bgr ? GraphicsPixelFormat::BGRa10p : GraphicsPixelFormat::RGBa10p)
                             : (bgr ? GraphicsPixelFormat::BGR10p : GraphicsPixelFormat::RGB10p))
                    : (alpha ? (bgr ? GraphicsPixelFormat::BGRa12p : GraphicsPixelFormat::RGBa12p)
                             : (bgr ? GraphicsPixelFormat::BGR12p : GraphicsPixelFormat::RGB12p)),
                std::nullopt};
    }

    ImageSamples makeFullDepthSource(const int bits, const bool bgr, const bool alpha, const bool padding,
                                     const Order order, const int width, const int height)
    {
        const int components = alpha || padding ? 4 : 3;
        const int storedBits = order == Order::Packed ? bits : 16;
        const int active = (width * components * storedBits + 7) / 8;
        const PixelLayout layout = rgbLayout(bits, bgr, alpha, padding, order);
        ImageSamples source;
        source.width = width;
        source.height = height;
        source.stride = active + 4;
        source.format = layout.format;
        source.arrangement = layout.arrangement;
        source.bytes.assign(static_cast<std::size_t>(source.stride * height), 0U);
        const auto original = [&](const int y, const int x, const int channel) {
            const unsigned base = 1U << (bits - 1);
            const unsigned values[] = {base, base / 2U, base / 4U, base + base / 4U};
            return values[channel] + static_cast<unsigned>(y * (1 << (bits - 8)) + x);
        };
        for (int y = 0; y < height; ++y)
        {
            auto* row = source.bytes.data() + static_cast<std::size_t>(y) * source.stride;
            std::fill(row, row + active, std::uint8_t{0});
            std::fill(row + active, row + source.stride, std::uint8_t{0xA5});
            for (int x = 0; x < width; ++x)
                for (int component = 0; component < components; ++component)
                {
                    const int logical = bgr && (component == 0 || component == 2) ? 2 - component : component;
                    unsigned code = padding && component == 3 ? 0U : original(y, x, logical);
                    if (order == Order::HighBits) code <<= 16 - bits;
                    const int firstBit = (x * components + component) * storedBits;
                    for (int b = 0; b < storedBits; ++b)
                        if ((code & (1U << b)) != 0U)
                            row[(firstBit + b) / 8] |= static_cast<std::uint8_t>(1U << ((firstBit + b) % 8));
                }
        }
        return source;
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
        builder.addImage("alias", original);
        const GraphicsImageSource cropSource{crop, 2, 2, GraphicsPixelFormat::Mono8, 2, sizeof(crop)};
        auto derived = builder.addImage("crop", cropSource);
        derived.descriptor().derivedFromSources.push_back({"original", 0U});
        derived.descriptor().rasterCoverage =
            GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}};
        auto unknown = builder.addImage("unknown", cropSource);
        unknown.descriptor().rasterCoverage = GraphicsRasterCoverageReport{};
        const auto legacy = builder.addSourceComponent("legacy", layout, {{rows, sizeof(rows)}});
        builder.addImage("legacy-alias", legacy);

        const auto published = builder.publish();
        QVERIFY(published);
        const auto& frame = published.value();
        QCOMPARE(frame.images().size(), std::size_t(4));
        const auto view = frame.imageRasterCoverage("alias");
        QVERIFY(view && view->resourceId == "original");
        const GraphicsImageReader image(imageHandle(frame, 0U));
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
        const GraphicsImageReader cropped(imageHandle(frame, 1U));
        const auto croppedPlan = resolve(cropped, {});
        QCOMPARE(ImageHoverSampler::nativeHoverText(cropped, croppedPlan, QPoint(0, 0), {}, complete),
                 QStringLiteral("X0 Y0 | Mono 0"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(cropped, croppedPlan, QPoint(1, 1), complete),
                 QStringLiteral("7"));
        const auto unconfirmed = frame.imageRasterCoverage("unknown");
        QVERIFY(unconfirmed && unconfirmed->resourceId == "unknown");
        const GraphicsImageReader unknownImage(imageHandle(frame, 2U));
        const auto unknownPlan = resolve(unknownImage, {});
        QCOMPARE(ImageHoverSampler::nativeHoverText(unknownImage, unknownPlan, QPoint(0, 0), {}, unconfirmed),
                 QStringLiteral("X0 Y0 | Unknown coverage"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(unknownImage, unknownPlan, QPoint(0, 0), unconfirmed),
                 QStringLiteral("Unknown"));
        const auto legacyCoverage = frame.imageRasterCoverage("legacy-alias");
        QVERIFY(!legacyCoverage);
        const GraphicsImageReader legacyImage(imageHandle(frame, 3U));
        const auto legacyPlan = resolve(legacyImage, {});
        QCOMPARE(ImageHoverSampler::nativeHoverText(legacyImage, legacyPlan, QPoint(2, 0), {}, legacyCoverage),
                 QStringLiteral("X2 Y0 | Mono 0"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(legacyImage, legacyPlan, QPoint(2, 0), legacyCoverage),
                 QStringLiteral("0"));
        const auto& bytes = frame.firstSourceComponent()->payload.partBytes.front();
        QCOMPARE(bytes.size(), sizeof(rows));
        QVERIFY(std::equal(bytes.begin(), bytes.end(), std::begin(rows)));
        const auto aliasBytes = imageBytes(imageHandle(frame, 0U));
        QCOMPARE(aliasBytes.data(), bytes.data());
        QVERIFY(aliasBytes.allocation() == bytes.allocation());
    }

    void measuredCoverageKeepsNumericValidityIndependent()
    {
        const float values[]{0.0F, std::numeric_limits<float>::quiet_NaN(), 12.25F, 9.0F};
        GraphicsFrameBuilder builder;
        const GraphicsImageSource source{values, 2, 2, GraphicsPixelFormat::Mono32f, 8, sizeof(values)};
        auto image = builder.addImage("complete", source);
        image.descriptor().rasterCoverage =
            GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}};
        const auto published = builder.publish();
        QVERIFY(published);
        const auto& frame = published.value();
        const auto coverage = frame.imageRasterCoverage("complete");
        QVERIFY(coverage && coverage->resourceId == "complete");
        const GraphicsImageReader payload(imageHandle(frame, 0U));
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
        const GraphicsImageSource source{values, 6, 1, GraphicsPixelFormat::Mono32f,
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
        const auto full = [&](std::size_t index, int x) {
            const GraphicsImageReader reader(imageHandle(frame, index));
            const auto& resource = frame.images()[index];
            return ImageHoverSampler::nativeHoverText(
                reader, resolve(reader, {}), QPoint(x, 0), {},
                frame.imageRasterCoverage(resource.descriptor.id), resource.descriptor.capture.content);
        };
        const auto compact = [&](std::size_t index, int x) {
            const GraphicsImageReader reader(imageHandle(frame, index));
            const auto& resource = frame.images()[index];
            return ImageHoverSampler::nativePixelValueText(
                reader, resolve(reader, {}), QPoint(x, 0),
                frame.imageRasterCoverage(resource.descriptor.id));
        };
        QCOMPARE(full(0, 0), QStringLiteral("X0 Y0 | Confidence 0"));
        QCOMPARE(full(0, 1), QStringLiteral("X1 Y0 | Confidence 0.5"));
        QCOMPARE(full(0, 2), QStringLiteral("X2 Y0 | Confidence 0.50000006"));
        QCOMPARE(full(0, 3), QStringLiteral("X3 Y0 | Confidence 1"));
        QCOMPARE(full(0, 4), QStringLiteral("X4 Y0 | Unavailable"));
        QCOMPARE(full(0, 5), QStringLiteral("X5 Y0 | Unknown coverage"));
        QCOMPARE(full(1, 4), QStringLiteral("X4 Y0 | Confidence 0"));
        QCOMPARE(full(2, 2), QStringLiteral("X2 Y0 | Mono 0.50000006"));
        QCOMPARE(full(2, 4), QStringLiteral("X4 Y0 | Mono 0"));
        QCOMPARE(compact(0, 1), QStringLiteral("0.5"));
        QCOMPARE(compact(0, 2), QStringLiteral("0.5"));
        QCOMPARE(compact(0, 4), QStringLiteral("Unavailable"));
        QCOMPARE(compact(0, 5), QStringLiteral("Unknown"));
        QCOMPARE(compact(1, 4), QStringLiteral("0"));
    }

    void nativeRasterIdentity_data() { addNativeRows(); }

    void nativeRasterIdentity()
    {
        QFETCH(int, formatCode);
        const auto& format = nativeFormats()[static_cast<std::size_t>(formatCode)];
        const GraphicsImageHandle source = makeSpecialSource(format);
        const GraphicsImageReader reader(source);
        const Plan plan = resolve(reader, {});
        QImage buffer;
        const auto full = convertGraphicsImageToQImage(reader, plan, buffer, {}, 1);
        QCOMPARE(full.isNull(), format.invalid || format.opaque);
        const QRect tileRect = normalizedNativeTileRect(reader, plan, QRect(3, 3, 7, 5));
        QCOMPARE(tileRect.isValid(), reader.info.componentBits != 0 && plan.decoder != Decoder::SourceView);
        const ImageColorView redOnly{ColorLayerModel::RGB, 1U};
        const auto tile = convertNativeTile(reader, plan, tileRect, tileRect.size(), {}, 1);
        const auto sampled = convertNativeTile(reader, resolve(reader, redOnly), tileRect, QSize(3, 2), redOnly, 1);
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
        QTest::addColumn<int>("variant");
        QTest::addColumn<int>("padding");
        QTest::addColumn<int>("declaredBits");
        QTest::addColumn<QByteArray>("expectedHash");
        // Captured on 15880cf, including raster format and size in each hash.
        QTest::newRow("packed10") << int(MonoVariant::Packed10) << 0 << 0
            << QByteArray("3d7560e5b275939c496e44d658f2b7477e44a272a16874019ef1c75ad5d9fdd7");
        QTest::newRow("packed12") << int(MonoVariant::Packed12) << 0 << 0
            << QByteArray("0d1dfe5609e51d06bcdf6addf39779e4b966f00e9b7bc526aefac504217fa15e");
        QTest::newRow("packed14") << int(MonoVariant::Packed14) << 0 << 0
            << QByteArray("532c7bffdcc655457f0a0b1973e0a576c0719ef073987087a01f817a113d2bbf");
        QTest::newRow("10-lsb") << int(MonoVariant::Low10) << 16 << 0
            << QByteArray("438a44d9d3bf9ccb86f8233fde009858f1b1b13a2b6d192501571e4e0e21218d");
        QTest::newRow("10-msb") << int(MonoVariant::High10) << 16 << 0
            << QByteArray("76ce117181c75c356b0c3eb2a81b45dd03d665e90eb0fbdeb0d721d1ecfd9531");
        QTest::newRow("12-lsb") << int(MonoVariant::Low12) << 16 << 0
            << QByteArray("459414edd3414c0348bb595b09c37869c167c99d4521dd1643da1f7a76d0e3f3");
        QTest::newRow("12-msb") << int(MonoVariant::High12) << 16 << 0
            << QByteArray("aaec2f53117af296111b0cf8d86e8ea5e473b69e2c94534f060c51db083e5f22");
        QTest::newRow("12-packed-declared-10") << int(MonoVariant::Packed12Declared10) << 0 << 10
            << QByteArray("fa2efd66d17bf01fb3e21744d03202e5448df74331f138235b1772a8911677d1");
        QTest::newRow("16-container-declared-12") << int(MonoVariant::Mono16Declared12) << 0 << 12
            << QByteArray("9d792737044a7fae2f77fb40f542363dee73869e837aedfecf3ddf4222c6e9b2");
    }

    void monoWindowRasterIdentity()
    {
        QFETCH(int, variant);
        QFETCH(int, padding);
        QFETCH(int, declaredBits);
        QFETCH(QByteArray, expectedHash);
        auto source = makeMonoWindowSource(static_cast<MonoVariant>(variant), padding);
        --source.width;
        source.significantBits = static_cast<std::uint8_t>(declaredBits);
        const auto handle = publishedImage(source);
        QVERIFY(handle);
        const GraphicsImageReader reader(handle);
        QVERIFY(reader.isValid());

        QImage buffer;
        ImageDisplayTransform transform;
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (const ImageColorView view : {
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 8, 0},
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 8, 5},
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 3, 2},
                 ImageColorView{ColorLayerModel::Mono, 0, 16, 1, 15}})
        {
            const Plan plan = resolve(reader, view);
            for (const QSize& size : {QSize(), QSize(7, 4)})
            {
                transform.setNativeSourceImage(reader, plan, buffer, size, 1);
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
                    const auto display = convertNativeTile(reader, plan, request, size, view, 1);
                    QCOMPARE(display.format(), QImage::Format_Grayscale8);
                    addRaster(hash, display);
                }
            }
        }
        QCOMPARE(hash.result().toHex(), expectedHash);
    }

    void packedStrideEdgeTilesReadLikeFullFrameAndHover_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<int>("orderCode");
        QTest::addColumn<int>("width");
        // Widths whose narrow right-edge tiles span exactly 2 bytes per pixel,
        // which a byte-extent rule would mistake for 16-bit words.
        for (const Order order : {Order::Packed, Order::LowBits, Order::HighBits, Order::PackedPairs})
        {
            const char* const name = order == Order::Packed ? "packed"
                : order == Order::LowBits ? "lsb" : order == Order::HighBits ? "msb" : "pairs";
            QTest::newRow(qPrintable(QStringLiteral("10-%1-w13").arg(name))) << 10 << int(order) << 13;
            QTest::newRow(qPrintable(QStringLiteral("12-%1-w15").arg(name))) << 12 << int(order) << 15;
            if (order != Order::PackedPairs)
                QTest::newRow(qPrintable(QStringLiteral("14-%1-w7").arg(name))) << 14 << int(order) << 7;
        }
    }

    void packedStrideEdgeTilesReadLikeFullFrameAndHover()
    {
        QFETCH(int, bits);
        QFETCH(int, orderCode);
        QFETCH(int, width);
        const auto order = static_cast<Order>(orderCode);
        const MonoLayout layout = monoLayout(bits, order);
        const int storedBits = layout.storedBits;
        const int stride = (width * storedBits + 7) / 8;
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(stride * 4));
        for (int i = 0; i < stride * 4; ++i)
            bytes[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i * 97 + 41);
        ImageSamples samples;
        samples.width = width;
        samples.height = 4;
        samples.stride = stride;
        samples.format = layout.format;
        samples.arrangement = layout.arrangement;
        samples.bytes.resize(static_cast<std::size_t>(stride * 4));
        for (int i = 0; i < stride * 4; ++i)
            samples.bytes[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i * 97 + 41);
        const auto handle = publishedImage(samples);
        QVERIFY(handle);
        const GraphicsImageReader reader(handle);
        QVERIFY(reader.isValid());

        for (const ImageColorView view : {ImageColorView{ColorLayerModel::Mono, 0, 16, 8, 0},
                                          ImageColorView{ColorLayerModel::Mono, 0, 16, 8, 16}})
        {
            const Plan plan = resolve(reader, view);
            QCOMPARE(plan.stage, Stage::MonoWindow);
            QCOMPARE(plan.tile.storedBitsPerPixel, storedBits);
            QImage buffer;
            ImageDisplayTransform transform;
            transform.setNativeSourceImage(reader, plan, buffer, {}, 1);
            const QImage full = transform.displayImage();
            QCOMPARE(full.size(), QSize(width, 4));
            const int shift = plan.view.monoShift;
            const int mask = (1 << plan.view.monoWindowBits) - 1;
            for (int edgeWidth = 1; edgeWidth <= 3; ++edgeWidth)
            {
                const QRect rect = normalizedNativeTileRect(
                    reader, plan, QRect(width - edgeWidth, 0, edgeWidth, 4));
                const QImage tile = convertNativeTile(reader, plan, rect, {}, view, 1);
                QCOMPARE(tile.size(), rect.size());
                for (int y = rect.top(); y <= rect.bottom(); ++y)
                {
                    const auto* line = reader.data() + static_cast<std::size_t>(y) * reader.stride;
                    for (int x = rect.left(); x <= rect.right(); ++x)
                    {
                        const unsigned code = NativePixelDecoding::readComponent(line, x, bits, order);
                        const auto expected = static_cast<int>((code >> shift) & mask);
                        QCOMPARE(int(full.constScanLine(y)[x]), expected);
                        QCOMPARE(int(tile.constScanLine(y - rect.top())[x - rect.left()]), expected);
                        QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)),
                                 QString::number(code));
                    }
                }
            }
        }
    }

    void biColorReadoutRetainsExactlyTwoCodes_data()
    {
        QTest::addColumn<QString>("pattern");
        QTest::addColumn<int>("orderCode");
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("greenFirst");
        QTest::addColumn<bool>("redFirst");
        struct Phase { const char* name; bool greenFirst, redFirst; };
        const Phase phases[] = {
            {"rgbg", false, true},
            {"grgb", true, true},
            {"bgrg", false, false},
            {"gbgr", true, false},
        };
        const int depths[] = {8, 10, 12};
        for (const auto& phase : phases)
            for (const int depth : depths)
                for (const Order order : {Order::Packed, Order::LowBits, Order::HighBits})
                {
                    if (depth == 8 && order != Order::Packed) continue;
                    const char* layout = order == Order::Packed ? "packed" : order == Order::LowBits ? "low" : "high";
                    QTest::newRow(qPrintable(QStringLiteral("%1-%2-%3").arg(QString::fromLatin1(phase.name))
                        .arg(depth).arg(QString::fromLatin1(layout))))
                        << QString::fromLatin1(phase.name) << int(order) << depth << phase.greenFirst << phase.redFirst;
                }
    }

    void biColorReadoutRetainsExactlyTwoCodes()
    {
        QFETCH(QString, pattern);
        QFETCH(int, orderCode);
        QFETCH(int, bits);
        QFETCH(bool, greenFirst);
        QFETCH(bool, redFirst);
        constexpr int width = 4, height = 2;
        const auto order = static_cast<Order>(orderCode);
        const ImageSamples source = makeBiColorSource(pattern, bits, order, width, height);
        const auto handle = publishedImage(source);
        QVERIFY(handle);
        const GraphicsImageReader reader(handle);
        QVERIFY(reader.isValid());
        const auto original = [&](const int y, const int x, const bool green) {
            return (1U << (bits - (green ? 1 : 2))) + static_cast<unsigned>(x + 3 * y);
        };
        const auto plan = ImageDisplayPlan::resolve(reader, {});
        QCOMPARE(plan.decoder, ImageDisplayPlan::Decoder::BiColor);
        QCOMPARE(plan.hover, ImageDisplayPlan::Hover::BiColorRaw);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const auto channel = ((x & 1) == 0) == redFirst ? QStringLiteral("R") : QStringLiteral("B");
                const auto greenCode = original(y, x, true);
                const auto other = original(y, x, false);
                const auto measuredGreen = GraphicsCpu::sampleAnalysisPixel(reader, x, y,
                    GraphicsCpu::AnalysisPixelChannel::Green);
                const auto measuredOther = GraphicsCpu::sampleAnalysisPixel(reader, x, y,
                    GraphicsCpu::AnalysisPixelChannel::RedOrBlue);
                QVERIFY(measuredGreen && measuredOther);
                QCOMPARE(*measuredGreen, static_cast<double>(greenCode));
                QCOMPARE(*measuredOther, static_cast<double>(other));
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y)),
                         QStringLiteral("G %1\n%2 %3").arg(greenCode).arg(channel).arg(other));
                QCOMPARE(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y)),
                         QStringLiteral("X%1 Y%2 | Raw G %3 %4 %5").arg(x).arg(y).arg(greenCode).arg(channel).arg(other));
            }
    }

    void fullDepthRgbReadoutSeparatesIdenticalDisplayColors_data()
    {
        QTest::addColumn<int>("alignment");
        QTest::addColumn<int>("bits");
        QTest::addColumn<bool>("bgr");
        QTest::addColumn<bool>("alpha");
        QTest::addColumn<bool>("padding");
        struct Case { const char* name; int bits; bool bgr; bool alpha; bool padding = false; };
        for (const auto& fixture : {
                 Case{"rgb10", 10, false, false},
                 Case{"bgr10", 10, true, false},
                 Case{"rgb12", 12, false, false},
                 Case{"bgr12", 12, true, false},
                 Case{"rgb14", 14, false, false},
                 Case{"bgr14", 14, true, false},
                 Case{"rgba10", 10, false, true},
                 Case{"bgra10", 10, true, true},
                 Case{"rgba12", 12, false, true},
                 Case{"bgra12", 12, true, true},
                 Case{"rgba14", 14, false, true},
                 Case{"bgra14", 14, true, true},
                 Case{"rgb16", 16, false, false},
                 Case{"bgr16", 16, true, false},
                 Case{"rgba16", 16, false, true},
                 Case{"bgra16", 16, true, true},
                 Case{"rgbx10", 10, false, false, true},
                 Case{"rgbx12", 12, false, false, true},
                 Case{"rgbx14", 14, false, false, true},
                 Case{"rgbx16", 16, false, false, true}})
        {
            for (const Order alignment : {Order::Packed, Order::LowBits, Order::HighBits})
            {
                if (fixture.bits == 16 && alignment != Order::Packed) continue;
                const auto name = alignment == Order::Packed ? "packed"
                    : alignment == Order::LowBits ? "lsb" : "msb";
                QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(QString::fromLatin1(fixture.name), QString::fromLatin1(name))))
                    << int(alignment) << fixture.bits << fixture.bgr << fixture.alpha << fixture.padding;
            }
        }
    }

    void fullDepthRgbReadoutSeparatesIdenticalDisplayColors()
    {
        QFETCH(int, alignment);
        QFETCH(int, bits);
        QFETCH(bool, bgr);
        QFETCH(bool, alpha);
        QFETCH(bool, padding);
        constexpr int width = 3, height = 2;
        const auto order = static_cast<Order>(alignment);
        const ImageSamples source = makeFullDepthSource(bits, bgr, alpha, padding, order, width, height);
        const auto handle = publishedImage(source);
        QVERIFY(handle);
        const GraphicsImageReader reader(handle);
        QVERIFY(reader.isValid());
        const auto original = [&](const int y, const int x, const int channel) {
            const unsigned base = 1U << (bits - 1);
            const unsigned values[] = {base, base / 2U, base / 4U, base + base / 4U};
            return values[channel] + static_cast<unsigned>(y * (1 << (bits - 8)) + x);
        };
        const auto plan = resolve(reader, {});
        QImage buffer;
        const QImage display = convertGraphicsImageToQImage(reader, buffer, {}, 1);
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
                    QVERIFY(!GraphicsCpu::sampleAnalysisPixel(reader, x, y, GraphicsCpu::AnalysisPixelChannel::Alpha));
                }
                if (alpha)
                {
                    const auto a = original(y, x, 3);
                    hover += QStringLiteral(" | A %1").arg(a);
                    label += QStringLiteral("\nA %1").arg(a);
                }
                const auto actualHover = ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y));
                const auto actualLabel = ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(x, y));
                const auto diagnostic = QStringLiteral("hover {%1}, expected {%2}; label {%3}, expected {%4}")
                    .arg(actualHover, hover, actualLabel, label);
                QVERIFY2(actualHover == hover && actualLabel == label, qPrintable(diagnostic));
            }
    }

    /** Two numbers that are the same as float have the two ends of the window, and are read as they are. */
    void doublesKeepTheirContrast()
    {
        const auto image = publishedImage(paddedImage(GraphicsPixelFormat::Data64f, 3, 1, 27,
            std::vector<double>{16777216.0, 16777217.0, std::numeric_limits<double>::quiet_NaN()}));
        QVERIFY(image);
        const auto stored = imageBytes(image);
        const std::vector<std::uint8_t> before(stored.begin(), stored.end());
        const GraphicsImageReader reader(displayableImage(image));
        QCOMPARE(reader.data(), stored.data());
        ImageColorView view;
        view.scalarAutoRange = true;
        const auto plan = resolve(reader, view);
        QCOMPARE(plan.decoder, Decoder::WideScalar);
        QImage buffer;
        const QImage display = convertGraphicsImageToQImage(reader, plan, buffer, {}, 1, view);
        QCOMPARE(display.pixelColor(0, 0), QColor(0, 0, 0));
        QCOMPARE(display.pixelColor(1, 0), QColor(255, 255, 255));

        QVERIFY(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(0, 0)).endsWith(QStringLiteral(" 16777216")));
        QVERIFY(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(1, 0)).endsWith(QStringLiteral(" 16777217")));
        QVERIFY(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(2, 0)).endsWith(QStringLiteral(" --")));
        QCOMPARE(GraphicsCpu::sampleAnalysisPixel(reader, 1, 0, GraphicsCpu::AnalysisPixelChannel::Raw), std::optional<double>(16777217.0));
        const auto measured = GraphicsCpu::measureRectangle(reader, {1.0, 0.0, 3.0, 1.0, 0.0});
        QVERIFY(measured);
        QCOMPARE(measured.value().count, std::uint64_t(2));
        QCOMPARE(measured.value().mean, 16777216.5);
        QVERIFY(std::equal(before.begin(), before.end(), stored.begin()));
    }

    void extremeFiniteScalarWindow()
    {
        const auto image = publishedImage(paddedImage(GraphicsPixelFormat::Data64f, 4, 1, 35,
            std::vector<double>{-1e308, 0.0, 1e308, std::numeric_limits<double>::quiet_NaN()}));
        QVERIFY(image);
        const GraphicsImageReader reader(displayableImage(image));
        for (const bool autoRange : {true, false}) {
            ImageColorView view;
            view.scalarAutoRange = autoRange;
            view.scalarMinimum = -1e308;
            view.scalarMaximum = 1e308;
            const auto plan = resolve(reader, view);
            QCOMPARE(plan.decoder, Decoder::WideScalar);
            QImage buffer;
            const auto display = convertGraphicsImageToQImage(reader, plan, buffer, {}, 1, view);
            QCOMPARE(display.pixelColor(0, 0), QColor(0, 0, 0));
            QCOMPARE(display.pixelColor(1, 0), QColor(128, 128, 128));
            QCOMPARE(display.pixelColor(2, 0), QColor(255, 255, 255));
            QCOMPARE(display.pixelColor(3, 0), QColor(0, 0, 0));
        }
        const auto constant = publishedImage(paddedImage(GraphicsPixelFormat::Data64f, 2, 1, 19,
            std::vector<double>{1e308, 1e308}));
        const GraphicsImageReader constantReader(displayableImage(constant));
        const ImageColorView autoView;
        const auto constantPlan = resolve(constantReader, autoView);
        QImage buffer;
        const auto constantDisplay = convertGraphicsImageToQImage(
            constantReader, constantPlan, buffer, {}, 1, autoView);
        QCOMPARE(constantDisplay.pixelColor(0, 0), QColor(127, 127, 127));
        QCOMPARE(constantDisplay.pixelColor(1, 0), QColor(127, 127, 127));
    }

    /** A stored double is shown as the shortest text that reads back to the same number; float is unchanged. */
    void storedDoubleReadoutIsShortest()
    {
        const double third = 1.0 / 3.0;
        const double sum = 0.1 + 0.2;
        const auto image = publishedImage(paddedImage(GraphicsPixelFormat::Data64f, 4, 1, 35,
            std::vector<double>{sum, 0.3, third, -0.0}));
        QVERIFY(image);
        const GraphicsImageReader reader(image);
        const auto plan = resolve(reader, {});
        const auto endsWith = [&](const int x, const QString& text) {
            return ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, 0)).endsWith(QStringLiteral(" ") + text);
        };
        QVERIFY(endsWith(0, QStringLiteral("0.30000000000000004")));
        QVERIFY(endsWith(1, QStringLiteral("0.3")));
        QVERIFY(endsWith(2, QString::number(third, 'g', QLocale::FloatingPointShortest)));
        QCOMPARE(QString::number(third, 'g', QLocale::FloatingPointShortest), QStringLiteral("0.3333333333333333"));
        QVERIFY(endsWith(3, QString::number(-0.0, 'g', QLocale::FloatingPointShortest)));
        // Compact pixel labels keep their few digits.
        QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(0, 0)), QStringLiteral("0.3"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(1, 0)), QStringLiteral("0.3"));

        // A stored float keeps nine significant digits in the detailed readout.
        const float tenth = 0.1f;
        const auto floatImage = publishedImage(paddedImage(GraphicsPixelFormat::Data32f, 1, 1, 0,
            std::vector<float>{tenth}));
        QVERIFY(floatImage);
        const GraphicsImageReader floatReader(floatImage);
        const auto floatPlan = resolve(floatReader, {});
        QCOMPARE(ImageHoverSampler::nativeHoverText(floatReader, floatPlan, QPoint(0, 0)),
                 QStringLiteral("X0 Y0 | Mono ") + QString::number(double(tenth), 'g', 9));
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

        const std::vector<std::uint8_t> codes{23, 0, 0, 0};
        QImage buffer;
        ImageDisplayTransform transform;
        for (const auto& variant : {std::pair<GraphicsPixelFormat, int>{GraphicsPixelFormat::Mono16, 4},
                                    std::pair<GraphicsPixelFormat, int>{GraphicsPixelFormat::Mono12p, 3}})
        {
            ImageSamples source;
            source.width = 2;
            source.height = 1;
            source.stride = variant.second;
            source.format = variant.first;
            source.significantBits = declaredBits;
            source.bytes = codes;
            const auto handle = publishedImage(source);
            QVERIFY(handle);
            const GraphicsImageReader reader(handle);
            QVERIFY(reader.isValid());
            const Plan plan = resolve(reader, narrowWindow);
            QCOMPARE(plan.stage, Stage::MonoWindow);
            transform.setNativeSourceImage(reader, plan, buffer, {}, 1);
            check(transform.displayImage(), transform.view());
            if (variant.first == GraphicsPixelFormat::Mono12p)
                check(convertNativeTile(reader, plan, QRect(0, 0, 2, 1), {}, narrowWindow, 1), plan.view);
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
        const auto& format = nativeFormats()[static_cast<std::size_t>(formatCode)];
        const GraphicsImageReader source(makeSpecialSource(format));
        const auto& expected = kNativePlans[formatCode];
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
        QCOMPARE(plan.tile.componentBits, tileSupported ? format.bits : 0);
        QCOMPARE(plan.tile.componentCount, tileSupported ? format.count : 0);
        QCOMPARE(plan.tile.phaseSensitive, expected.decoder == Decoder::Bayer || expected.decoder == Decoder::BiColor);
        QCOMPARE(plan.tile.ycbcr422, expected.decoder == Decoder::YCbCr422);
        QCOMPARE(plan.tileAlignment, expected.alignment);
        QCOMPARE(plan.tile.storedBitsPerPixel, tileSupported ? format.bits * format.count : 0);
    }

    void bgrx32PreservesOpaqueColorWithoutAlpha()
    {
        // Native BGRX may carry any non-sample X byte; the separate standard
        // PFNC BGR8a32 alias fixture uses its required zero alignment bytes.
        constexpr std::array<std::uint8_t,12> bytes{32,64,192,0,168,110,12,199,0xA1,0xA2,0xA3,0xA4};
        const std::vector<std::uint8_t> storedBytes(bytes.begin(), bytes.end());
        ImageSamples bgrxSamples;
        bgrxSamples.width = 2; bgrxSamples.height = 1; bgrxSamples.stride = 12;
        bgrxSamples.arrangement = slotArrangement({Role::Blue, Role::Green, Role::Red, Role::Unknown}, 8);
        bgrxSamples.bytes = storedBytes;
        const auto image = publishedImage(bgrxSamples);
        QVERIFY(image);
        const GraphicsImageReader bgrxReader(image);
        const auto plan=resolve(bgrxReader,{});
        QImage buffer;
        const auto rgb=convertGraphicsImageToQImage(bgrxReader,plan,buffer,{},1);
        QCOMPARE(rgb.pixelColor(0,0),QColor(192,64,32,255));
        QCOMPARE(rgb.pixelColor(1,0),QColor(12,110,168,255));
        using C=GraphicsCpu::AnalysisPixelChannel;
        QVERIFY(GraphicsCpu::sampleAnalysisPixel(bgrxReader,0,0,C::Red)==192);
        QVERIFY(GraphicsCpu::sampleAnalysisPixel(bgrxReader,1,0,C::Blue)==168);
        QVERIFY(!GraphicsCpu::sampleAnalysisPixel(bgrxReader,0,0,C::Alpha));
        QVERIFY(!GraphicsCpu::sampleAnalysisPixel(bgrxReader,1,0,C::Alpha));
        QCOMPARE(ImageHoverSampler::nativeHoverText(bgrxReader,plan,QPoint(1,0)),
            QStringLiteral("X1 Y0 | RGB 12 110 168"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(bgrxReader,plan,QPoint(1,0)),
            QStringLiteral("R 12\nG 110\nB 168"));
        const auto sampled=convertNativeTile(bgrxReader,plan,QRect(1,0,1,1),QSize(1,1),{},1);
        QCOMPARE(sampled.pixelColor(0,0),QColor(12,110,168,255));

        // Same complete bytes interpreted as actual BGRA preserve the
        // independently measured alpha; an X type is a deliberate choice.
        ImageSamples actualAlphaSamples = bgrxSamples;
        actualAlphaSamples.arrangement.reset();
        actualAlphaSamples.format = GraphicsPixelFormat::BGRa8;
        const auto actualAlpha = publishedImage(actualAlphaSamples);
        const GraphicsImageReader alphaReader(actualAlpha);
        QImage alphaBuffer;
        const auto alpha=convertGraphicsImageToQImage(alphaReader,alphaBuffer,{},1);
        QCOMPARE(alpha.pixelColor(0,0),QColor(192,64,32,0));
        QCOMPARE(alpha.pixelColor(1,0),QColor(12,110,168,199));
        QVERIFY(GraphicsCpu::sampleAnalysisPixel(alphaReader,1,0,C::Alpha)==199.0);
        ImageSamples rgbaSamples = bgrxSamples;
        rgbaSamples.arrangement.reset();
        rgbaSamples.format = GraphicsPixelFormat::RGBa8;
        const auto rgba = publishedImage(rgbaSamples);
        const GraphicsImageReader rgbaReader(rgba);
        QImage rgbaBuffer;
        const auto trueRgba=convertGraphicsImageToQImage(rgbaReader,rgbaBuffer,{},1);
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
        const auto stored = imageBytes(image);
        QCOMPARE(stored.size(), bytes.size());
        QVERIFY(std::equal(bytes.begin(),bytes.end(),stored.begin()));
    }

    void rgba32AndRgbMasks()
    {
        const auto source = makeBasicSource(GraphicsPixelFormat::RGBa8, 8, 4);
        QCOMPARE(resolve(publishedReader(source), {}).decoder, Decoder::Rgba32View);
        QVERIFY(resolve(publishedReader(source), {}).directView);
        const Plan sampled = resolve(publishedReader(source), {}, QSize(8, 5));
        QCOMPARE(sampled.decoder, Decoder::InterleavedRgb);
        QVERIFY(!sampled.directView);
        const ImageColorView redOnly{ColorLayerModel::RGB, 1U};
        const Plan masked = resolve(publishedReader(source), redOnly);
        QCOMPARE(masked.decoder, Decoder::InterleavedRgb);
        QCOMPARE(masked.stage, Stage::RgbMask);
        QCOMPARE(masked.displayFormat, QImage::Format_RGBA8888);
        QVERIFY(!masked.directView);

        const Plan unalignedStride = resolve(publishedReader(makeBasicSource(GraphicsPixelFormat::RGBa8, 8, 4, 1)), {});
        QCOMPARE(unalignedStride.decoder, Decoder::InterleavedRgb);
        QVERIFY(!unalignedStride.directView);
        ImageSamples unalignedData = makeBasicSource(GraphicsPixelFormat::RGBa8, 8, 4, 4);
        unalignedData.height = 9; // Keep the final advertised row backed by storage.
        GraphicsFrameAssembler unalignedBuilder;
        auto region = unalignedBuilder.reserve<std::uint8_t>(unalignedData.bytes.size()).value();
        std::memcpy(region.data(), unalignedData.bytes.data(), unalignedData.bytes.size());
        const auto fullSpan = unalignedBuilder.seal(std::move(region));
        unalignedData.addTo(unalignedBuilder, fullSpan.subspan(1, fullSpan.size() - 1), "image");
        const auto unalignedFrame = std::move(unalignedBuilder).publish();
        QVERIFY(unalignedFrame);
        const GraphicsImageReader unalignedReader(imageHandle(unalignedFrame.value(), 0U));
        QVERIFY(unalignedReader.isValid());
        const Plan unaligned = resolve(unalignedReader, {});
        QCOMPARE(unaligned.decoder, Decoder::InterleavedRgb);
        QVERIFY(!unaligned.directView);

        for (const std::size_t index : {9U, 30U, 71U, 14U, 40U, 10U, 12U, 25U})
        {
            const GraphicsImageReader image(publishedReader(makeSource(nativeFormats()[index])));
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
        auto packed = makeBasicSource(GraphicsPixelFormat::Mono12p, 12, 1);
        compareProfile(resolve(publishedReader(packed), window).profile, &ImageRenderingPolicy::kMono12Packed);
        window.monoWindowBits = 7;
        QVERIFY(resolve(publishedReader(packed), window).profile == nullptr);
        window.monoWindowBits = 8;
        packed.significantBits = 10;
        QCOMPARE(resolve(publishedReader(packed), window).monoSourceBits, 10U);
        packed = makeWrittenSource(GraphicsPixelFormat::Mono12, std::nullopt, 12, 1, 8);
        const Plan wordMono = resolve(publishedReader(packed), window);
        QCOMPARE(wordMono.tile.storedBitsPerPixel, 16);
        QCOMPARE(wordMono.tileAlignment, 1);
        QVERIFY(wordMono.profile == nullptr);
        auto bayer = makeWrittenSource(GraphicsPixelFormat::Unknown,
            mosaicSlot(10, 16, true, {Role::Red, Role::Green, Role::Green, Role::Blue}), 10, 1, 12);
        const Plan wordBayer = resolve(publishedReader(bayer), {});
        QCOMPARE(wordBayer.tile.storedBitsPerPixel, 16);
        QCOMPARE(wordBayer.tileAlignment, 2);
        QVERIFY(wordBayer.tile.phaseSensitive);

        auto mono16 = makeBasicSource(GraphicsPixelFormat::Mono16, 16, 1);
        mono16.significantBits = 12;
        const Plan declared = resolve(publishedReader(mono16), {});
        QCOMPARE(declared.monoSourceBits, 12U);
        QCOMPARE(declared.declaredMonoStatusBits, 12U);
        QCOMPARE(declared.view.monoShift, 4U);
        QCOMPARE(declared.stage, Stage::MonoWindow);
        mono16.significantBits = 8;
        const Plan lowBit = resolve(publishedReader(mono16), {});
        QCOMPARE(lowBit.stage, Stage::MonoWindow);
        QCOMPARE(lowBit.displayFormat, QImage::Format_Grayscale8);
        QCOMPARE(lowBit.view.monoWindowBits, 8U);
        QCOMPARE(lowBit.view.monoShift, 0U);

        auto wide = makeBasicSource(GraphicsPixelFormat::Mono32, 32, 1);
        wide.significantBits = 24;
        QCOMPARE(resolve(publishedReader(wide), {}).monoSourceBits, 8U);
        QCOMPARE(resolve(publishedReader(wide), {}).declaredMonoStatusBits, 24U);
        wide.format = GraphicsPixelFormat::Data32s;
        QCOMPARE(resolve(publishedReader(wide), {}).declaredMonoStatusBits, 0U);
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
