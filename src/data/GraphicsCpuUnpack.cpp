#include "data/GraphicsCpuUnpack.h"

#include "data/detail/GraphicsImageCodeReaders.h"
#include "engine/GraphicsFrameInternals.h"
#include <GraphicsEngine/frame/GraphicsFrameBuilder.h>
#include <GraphicsEngine/frame/GraphicsSourceView.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace GraphicsCpu {
namespace {

[[nodiscard]] bool fits(int start, int extent, int size) noexcept
{
    return start >= 0 && extent > 0 && extent <= size && start <= size - extent;
}

void writeCode(std::uint8_t* target, std::uint16_t code) noexcept
{
    target[0] = static_cast<std::uint8_t>(code & 0xffU);
    target[1] = static_cast<std::uint8_t>(code >> 8U);
}

} // namespace

GraphicsResult<GraphicsImage> unpackImageCodes(
    GraphicsFrameContext& context, const GraphicsImage& source, const UnpackImageOptions options)
{
    using Family = GraphicsImagePixelFamily;
    using Format = GraphicsImagePixelFormat;
    const auto& info = graphicsImagePixelFormatInfo(source.pixelFormat);
    const bool color = info.family == Family::Rgb;
    const bool monochrome = info.family == Family::Binary
        || (info.family == Family::Mono && info.componentBits <= 16U);
    if ((!color && !monochrome) || !source.isValid())
        return GraphicsFrameError::InvalidInput;

    const auto area = options.region.value_or(ImageRect{0, 0, source.width, source.height});
    if (!fits(area.x, area.width, source.width) || !fits(area.y, area.height, source.height))
        return GraphicsFrameError::InvalidInput;
    const bool natural = options.outputWidth == 0 && options.outputHeight == 0;
    const int width = natural ? area.width : options.outputWidth;
    const int height = natural ? area.height : options.outputHeight;
    if (width <= 0 || height <= 0)
        return GraphicsFrameError::InvalidInput;

    const int components = color ? (info.alpha ? 4 : 3) : 1;
    const int bytesPerPixel = components * 2;
    if (width > (std::numeric_limits<int>::max)() / bytesPerPixel)
        return GraphicsFrameError::Capacity;
    const int stride = width * bytesPerPixel;
    const auto rowBytes = static_cast<std::size_t>(stride);
    if (static_cast<std::size_t>(height) > (std::numeric_limits<std::size_t>::max)() / rowBytes)
        return GraphicsFrameError::Capacity;

    try
    {
        GraphicsFrameAssembler builder(context);
        auto reservation = builder.reserve<std::uint8_t>(rowBytes * static_cast<std::size_t>(height));
        if (!reservation)
            return reservation.error();
        auto output = std::move(reservation).value();
        for (int y = 0; y < height; ++y)
        {
            const int sourceY = area.y + detail::nearestSourceCoordinate(y, height, area.height);
            const auto* input = source.data() + static_cast<std::size_t>(sourceY) * source.stride;
            auto* row = output.data() + static_cast<std::size_t>(y) * rowBytes;
            for (int x = 0; x < width; ++x)
            {
                const int sourceX = area.x + detail::nearestSourceCoordinate(x, width, area.width);
                auto* pixel = row + static_cast<std::size_t>(x) * bytesPerPixel;
                if (color)
                {
                    const auto codes = detail::readRgbCodes(input, static_cast<std::size_t>(sourceX),
                        info.componentBits, info.componentCount, info.bgr, info.alpha, source.packing);
                    writeCode(pixel, codes.red);
                    writeCode(pixel + 2, codes.green);
                    writeCode(pixel + 4, codes.blue);
                    if (info.alpha)
                        writeCode(pixel + 6, codes.alpha);
                }
                else
                    writeCode(pixel, detail::readMonoCode(input, sourceX, info.componentBits, source.packing));
            }
        }

        GraphicsImage image;
        image.pixels = builder.seal(std::move(output));
        image.width = width;
        image.height = height;
        image.stride = stride;
        image.pixelFormat = color ? (info.alpha ? Format::RGBA64 : Format::RGB48) : Format::Mono16;
        image.bitsPerPixel = bytesPerPixel * 8;
        if (monochrome)
        {
            const auto declared = source.declaredMonoSourceBits;
            image.declaredMonoSourceBits = info.componentBits > 8U && declared > 0U && declared <= 16U
                ? declared : info.componentBits;
        }
        image.frameSequence = source.frameSequence;
        builder.addImage("unpacked", std::move(image));
        auto published = std::move(builder).publish();
        if (!published)
            return published.error();
        return published.value().images().front().payload;
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
}

namespace {
struct SingleSampleSourceRows
{
    std::uint64_t width, height, stride;
    std::size_t outputStride;
    int bits;
    bool continuous = false;
    GraphicsImagePixelFormat outputFormat = GraphicsImagePixelFormat::Unknown;
};

enum class CodeSemantic { Mono, Confidence, ConfidenceFloat, CoordinateC16, CoordinateShort, CoordinateFloat };

template<bool Signed, bool ContinuousHighBit = false, bool ContinuousBayer = false,
    CodeSemantic Semantic = CodeSemantic::Mono, bool ContinuousBinary = false, bool PackedConfidence = false,
    bool UnpackedConfidence = false>
GraphicsResult<SingleSampleSourceRows> describeSingleSampleSourceRows(const GraphicsSampleComponent& original) noexcept
{
    static_assert(!Signed || (!ContinuousHighBit && !ContinuousBayer && Semantic == CodeSemantic::Mono));
    static_assert(!ContinuousHighBit || (!ContinuousBayer && Semantic == CodeSemantic::Mono));
    static_assert(!ContinuousBayer || Semantic == CodeSemantic::Mono);
    static_assert(!ContinuousBinary || (!Signed && !ContinuousHighBit && !ContinuousBayer && Semantic == CodeSemantic::Mono));
    static_assert(!PackedConfidence || (!Signed && !ContinuousHighBit && !ContinuousBayer
        && !ContinuousBinary && Semantic == CodeSemantic::Mono));
    static_assert(!UnpackedConfidence || (!Signed && !ContinuousHighBit && !ContinuousBayer
        && !ContinuousBinary && !PackedConfidence && Semantic == CodeSemantic::Confidence));
    if (!original.isValid() || original.layout.parts.size() != 1U)
        return GraphicsFrameError::InvalidInput;
    const auto& part = original.layout.parts.front();
    const auto* format = graphics_frame_detail::sourceRasterFormat(original.layout, part);
    if (!format || format->authority != GraphicsFormatAuthority::Pfnc)
        return GraphicsFrameError::InvalidInput;
    const graphics_frame_detail::SourceImageInterpretation* bayer = nullptr;
    if constexpr (ContinuousBayer)
    {
        // Reuse the established exact standard alias table's CFA phase and
        // component depth, not a guessed mapping from bit count or label.
        // The line-padded inputs continue to use that native alias directly.
        if (part.raster && part.raster->boundary == GraphicsSampleRowBoundary::ImageContinuous)
            for (const auto& interpretation : graphics_frame_detail::kSourceImageViews)
            {
                if (interpretation.standardName != format->name
                    || interpretation.order != graphics_frame_detail::SourceImageOrder::LsbPacked)
                    continue;
                const auto& info = graphicsImagePixelFormatInfo(interpretation.pixelFormat);
                if (info.family == GraphicsImagePixelFamily::Bayer
                    && (info.componentBits == 10 || info.componentBits == 12 || info.componentBits == 14))
                {
                    bayer = &interpretation;
                    break;
                }
            }
    }
    // PFNC 2.5 §§6.3.1, 6.7: a p format is an LSB-first code sequence.
    // Preserve the existing byte-strided case. Complete low-bit Mono can
    // also be explicitly described as a contiguous image-wide code sequence.
    const int bits = [&]() {
        if constexpr (Signed) return format->name == "Mono8s" ? 8 : 0;
        else if constexpr (ContinuousHighBit)
        {
            // The line-padded high-bit identities already have exact native
            // aliases. Only the separately declared image-continuous family
            // needs this existing code-container projection.
            if (!part.raster || part.raster->boundary != GraphicsSampleRowBoundary::ImageContinuous) return 0;
            return format->name == "Mono10p" ? 10 : format->name == "Mono12p" ? 12
                : format->name == "Mono14p" ? 14 : 0;
        }
        else if constexpr (ContinuousBayer)
            return bayer ? int(graphicsImagePixelFormatInfo(bayer->pixelFormat).componentBits) : 0;
        else if constexpr (ContinuousBinary)
            return format->name == "Mono1p" && part.raster
                && part.raster->boundary == GraphicsSampleRowBoundary::ImageContinuous ? 1 : 0;
        else if constexpr (PackedConfidence)
            return format->kind == GraphicsRegisteredFormatKind::Confidence && format->name == "Confidence1p"
                && part.bitOrder == GraphicsSampleBitOrder::LeastSignificantFirst ? 1 : 0;
        else if constexpr (Semantic == CodeSemantic::CoordinateShort)
        {
            // The three exact C8/C10p/C12p standards describe codes, not
            // physical calibration. Qualify their existing complete,
            // explicitly byte-strided byte/LSB-packed scalar layouts.
            if (format->kind != GraphicsRegisteredFormatKind::Coordinate
                || !part.raster || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded
                || part.byteOrder != GraphicsSampleByteOrder::NotApplicable)
                return 0;
            if (format->name == "Coord3D_C8" && part.bitOrder == GraphicsSampleBitOrder::NotApplicable)
                return 8;
            if (part.bitOrder != GraphicsSampleBitOrder::LeastSignificantFirst) return 0;
            return format->name == "Coord3D_C10p" ? 10 : format->name == "Coord3D_C12p" ? 12 : 0;
        }
        else if constexpr (Semantic != CodeSemantic::Mono)
        {
            // Standalone Confidence and raw C16 diagnostics are not
            // calibrated coordinates, intensity or this grid's validity mask.
            // The existing integer forms require their qualified little-endian
            // words; floating Confidence requires native IEEE binary32 words.
            if (!part.raster || part.raster->boundary != GraphicsSampleRowBoundary::LinePadded
                || (part.bitOrder != GraphicsSampleBitOrder::NotApplicable
                    && part.bitOrder != GraphicsSampleBitOrder::Unspecified)) return 0;
            if constexpr (Semantic == CodeSemantic::Confidence)
            {
                if (format->kind != GraphicsRegisteredFormatKind::Confidence) return 0;
                if constexpr (UnpackedConfidence)
                    return format->name == "Confidence1" ? 8 : 0; // one unpacked byte per sample
                if (format->name == "Confidence8") return 8;
                if (format->name == "Confidence16" && part.byteOrder == GraphicsSampleByteOrder::LittleEndian) return 16;
            }
            else if constexpr (Semantic == CodeSemantic::ConfidenceFloat)
            {
                // The exact Confidence32f identity describes a floating
                // confidence value, not its normalization or Range relation.
                // Like the native Mono32f contract, require native IEEE words.
                const std::uint16_t one = 1U;
                const auto native = *reinterpret_cast<const std::uint8_t*>(&one) == 1U
                    ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
                if (format->kind == GraphicsRegisteredFormatKind::Confidence
                    && format->name == "Confidence32f" && part.byteOrder == native
                    && sizeof(float) == 4U && std::numeric_limits<float>::is_iec559)
                    return 32;
            }
            else if constexpr (Semantic == CodeSemantic::CoordinateFloat)
            {
                // C32f encoding alone supplies neither physical calibration
                // nor an axis/Range association. Require actual native IEEE
                // binary32 order for the standalone explicitly reported code.
                const std::uint16_t one = 1U;
                const auto native = *reinterpret_cast<const std::uint8_t*>(&one) == 1U
                    ? GraphicsSampleByteOrder::LittleEndian : GraphicsSampleByteOrder::BigEndian;
                if (format->kind == GraphicsRegisteredFormatKind::Coordinate
                    && format->name == "Coord3D_C32f" && part.byteOrder == native
                    && sizeof(float) == 4U && std::numeric_limits<float>::is_iec559)
                    return 32;
            }
            else if (format->kind == GraphicsRegisteredFormatKind::Coordinate
                && format->name == "Coord3D_C16" && part.byteOrder == GraphicsSampleByteOrder::LittleEndian) return 16;
            return 0;
        }
        else return format->name == "Mono2p" ? 2 : format->name == "Mono4p" ? 4 : 0;
    }();
    const auto outputFormat = Signed ? GraphicsImagePixelFormat::Mono32Signed
        : (Semantic == CodeSemantic::ConfidenceFloat || Semantic == CodeSemantic::CoordinateFloat) ? GraphicsImagePixelFormat::Mono32Float
        : (ContinuousBinary || PackedConfidence || UnpackedConfidence) ? GraphicsImagePixelFormat::Binary
        : bayer ? bayer->pixelFormat : GraphicsImagePixelFormat::Mono16;
    constexpr std::size_t outputBytes = Signed ? sizeof(std::int32_t)
        : (Semantic == CodeSemantic::ConfidenceFloat || Semantic == CodeSemantic::CoordinateFloat) ? sizeof(float) : 2U;
    const bool linePadded = part.raster && part.raster->boundary == GraphicsSampleRowBoundary::LinePadded
        && part.raster->rowStrideBits && *part.raster->rowStrideBits % 8U == 0U;
    const bool continuous = !Signed && part.raster && part.raster->boundary == GraphicsSampleRowBoundary::ImageContinuous
        && !part.raster->rowStrideBits && part.bitOrder == GraphicsSampleBitOrder::LeastSignificantFirst;
    if (bits == 0 || part.kind != GraphicsSampleStorageKind::Raster || part.encoding
        || part.firstBitOffset != 0U || !part.extent || !part.extent->height
        || (!linePadded && !continuous)
        || (!Signed && Semantic == CodeSemantic::Mono && ((part.bitOrder != GraphicsSampleBitOrder::LeastSignificantFirst
            && part.bitOrder != GraphicsSampleBitOrder::Unspecified)
            || (part.byteOrder != GraphicsSampleByteOrder::NotApplicable
                && part.byteOrder != GraphicsSampleByteOrder::Unspecified
                && part.byteOrder != GraphicsSampleByteOrder::LittleEndian))))
        return GraphicsFrameError::InvalidInput;
    const auto width = part.extent->width, height = *part.extent->height;
    if (original.layout.extent && (original.layout.extent->width != width || original.layout.extent->height != height))
        return GraphicsFrameError::InvalidInput;
    constexpr auto maxInt = std::uint64_t((std::numeric_limits<int>::max)());
    if (!width || !height) return GraphicsFrameError::InvalidInput;
    if (width > maxInt / outputBytes || height > maxInt) return GraphicsFrameError::Capacity;
    if (continuous)
    {
        // Interpretation is limited to the complete declared tight bitstream;
        // the original's admission and raw-byte extent are not changed.
        const auto outputStride = static_cast<std::size_t>(width) * outputBytes;
        if (height > (std::numeric_limits<std::size_t>::max)() / outputStride)
            return GraphicsFrameError::Capacity;
        const auto samples = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        if (samples > (std::numeric_limits<std::size_t>::max)() / static_cast<std::size_t>(bits))
            return GraphicsFrameError::Capacity;
        const auto sampleBits = samples * static_cast<std::size_t>(bits);
        const auto readable = sampleBits / 8U + (sampleBits % 8U != 0U ? 1U : 0U);
        if (original.partBytes.front().size() != readable) return GraphicsFrameError::InvalidInput;
        return SingleSampleSourceRows{width, height, 0U, outputStride, bits, true, outputFormat};
    }
    const auto stride = *part.raster->rowStrideBits / 8U;
    const auto rowBytes = (width * bits + 7U) / 8U;
    const auto lastRow = part.rowStartBit(height - 1U);
    const auto& bytes = original.partBytes.front();
    if (!lastRow || stride < rowBytes || stride > (std::numeric_limits<std::size_t>::max)()
        || *lastRow / 8U > bytes.size() || rowBytes > bytes.size() - *lastRow / 8U)
        return GraphicsFrameError::InvalidInput;
    const auto outputStride = static_cast<std::size_t>(width) * outputBytes;
    if (height > (std::numeric_limits<std::size_t>::max)() / outputStride)
        return GraphicsFrameError::Capacity;

    return SingleSampleSourceRows{width, height, stride, outputStride, bits, false, outputFormat};
}

template<bool Signed, bool ContinuousHighBit = false, bool ContinuousBayer = false,
    CodeSemantic Semantic = CodeSemantic::Mono, bool ContinuousBinary = false, bool PackedConfidence = false,
    bool UnpackedConfidence = false>
GraphicsResult<GraphicsFrame> deriveSingleSampleSourceRows(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    const auto sources = frame.sourceComponents();
    const auto source = std::find_if(sources.begin(), sources.end(), [&](const auto& resource) {
        return resource.descriptor.id == sourceId;
    });
    if (source == sources.end() || imageId.empty()) return GraphicsFrameError::InvalidInput;
    if constexpr (Semantic == CodeSemantic::CoordinateC16 || Semantic == CodeSemantic::CoordinateShort
        || Semantic == CodeSemantic::CoordinateFloat)
        if (!hasC16DiagnosticContent(source->descriptor.capture.content)) return GraphicsFrameError::InvalidInput;
    if constexpr (Semantic == CodeSemantic::ConfidenceFloat)
        if (!hasConfidence32fContent(source->descriptor.capture.content)) return GraphicsFrameError::InvalidInput;
    const auto alreadyNamed = [&](const auto& resources) {
        return std::any_of(resources.begin(), resources.end(), [&](const auto& resource) {
            return resource.descriptor.id == imageId;
        });
    };
    if (alreadyNamed(frame.images()) || alreadyNamed(frame.ranges())
        || alreadyNamed(frame.pointClouds()) || alreadyNamed(frame.surfaces()) || alreadyNamed(sources))
        return GraphicsFrameError::InvalidInput;

    const auto& original = source->payload;
    const auto rows = describeSingleSampleSourceRows<Signed, ContinuousHighBit, ContinuousBayer, Semantic,
        ContinuousBinary, PackedConfidence, UnpackedConfidence>(original);
    if (!rows) return rows.error();
    const auto [width, height, stride, outputStride, bits, continuous, outputFormat] = rows.value();
    const auto& bytes = original.partBytes.front();
    constexpr std::size_t outputBytes = Signed ? sizeof(std::int32_t)
        : (Semantic == CodeSemantic::ConfidenceFloat || Semantic == CodeSemantic::CoordinateFloat) ? sizeof(float) : 2U;

    try
    {
        GraphicsFrameAssembler builder(context);
        builder.revise(frame);
        GraphicsImage image;
        if constexpr (ContinuousBinary || PackedConfidence || UnpackedConfidence)
        {
            // The common complete-source qualification and existing code
            // reader are unchanged. The existing typed Binary builder owns
            // the derived row plan; compose measured 0/1 values, not shades.
            GraphicsFrameBuilder typed(context);
            auto binary = typed.addImage("binary", static_cast<int>(width), static_cast<int>(height), outputFormat);
            if (!binary) return typed.publish().error();
            auto* pixels = binary.data();
            if (!pixels) return GraphicsFrameError::Allocation;
            for (int y = 0; y < static_cast<int>(height); ++y)
            {
                const auto* input = bytes.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride);
                auto* row = pixels + static_cast<std::size_t>(y) * binary->stride;
                std::fill_n(row, binary->stride, std::uint8_t{0});
                for (int x = 0; x < static_cast<int>(width); ++x)
                {
                    const auto index = static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                        + static_cast<std::size_t>(x);
                    const auto code = continuous
                        ? detail::readComponent(bytes.data(), index, bits, GraphicsImagePacking::Packed)
                        : detail::readMonoCode(input, x, bits, GraphicsImagePacking::Packed);
                    auto sample = code;
                    if constexpr (UnpackedConfidence)
                    {
                        const auto bit = confidence1MeasuredBit(code);
                        if (!bit) return GraphicsFrameError::InvalidInput;
                        sample = *bit;
                    }
                    row[x / 8] |= static_cast<std::uint8_t>(sample << (x % 8));
                }
            }
            auto packed = typed.publish();
            if (!packed) return packed.error();
            image = packed.value().images().front().payload;
        }
        else
        {
            // Use the existing lossless Mono16, Mono32Signed, Mono32Float or
            // native CFA representation. The input is unchanged; one destination
            // holds the complete measured value, not its 8-bit display shade.
            auto reservation = builder.reserve<std::uint8_t>(outputStride * static_cast<std::size_t>(height));
            if (!reservation) return reservation.error();
            auto output = std::move(reservation).value();
            for (int y = 0; y < static_cast<int>(height); ++y)
            {
                auto* row = output.data() + static_cast<std::size_t>(y) * outputStride;
                if constexpr (Semantic == CodeSemantic::ConfidenceFloat || Semantic == CodeSemantic::CoordinateFloat)
                {
                    // The known complete native Float32 row is already the
                    // required value representation. Copy only measured
                    // words through the bounded source-span API, not row
                    // padding; never normalize or change the original.
                    const auto originalRow = bytes.subspan(
                        static_cast<std::size_t>(y) * static_cast<std::size_t>(stride), outputStride);
                    std::copy(originalRow.begin(), originalRow.end(), row);
                }
                else
                {
                    const auto* input = bytes.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride);
                    for (int x = 0; x < static_cast<int>(width); ++x)
                    {
                        auto* destination = row + static_cast<std::size_t>(x) * outputBytes;
                        if constexpr (Signed)
                        {
                            // PFNC 2.5 §5: s is two's complement, not an unsigned
                            // Mono8 code. Preserve the signed value in the existing
                            // host-endian scalar container without platform char casts.
                            const auto code = static_cast<std::int32_t>(input[x]);
                            const std::int32_t value = code < 128 ? code : code - 256;
                            std::memcpy(destination, &value, sizeof(value));
                        }
                        else if (continuous)
                        {
                            // The same scalar reader, with image-wide logical sample
                            // indices instead of inventing byte-strided row starts.
                            const auto index = static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                                + static_cast<std::size_t>(x);
                            writeCode(destination, static_cast<std::uint16_t>(detail::readComponent(
                                bytes.data(), index, bits, GraphicsImagePacking::Packed)));
                        }
                        else
                            writeCode(destination, detail::readMonoCode(input, x, bits, GraphicsImagePacking::Packed));
                    }
                }
            }
            image.pixels = builder.seal(std::move(output));
            image.width = static_cast<int>(width);
            image.height = static_cast<int>(height);
            image.stride = static_cast<int>(outputStride);
            image.pixelFormat = outputFormat;
            image.bitsPerPixel = static_cast<int>(outputBytes * 8U);
            if constexpr (ContinuousBayer)
                image.packing = GraphicsImagePacking::LowBits;
            else if constexpr (Semantic != CodeSemantic::ConfidenceFloat && Semantic != CodeSemantic::CoordinateFloat)
                image.declaredMonoSourceBits = static_cast<std::uint8_t>(bits);
        }
        const auto displayName = [&]() -> std::string_view {
            if constexpr (UnpackedConfidence) return "Confidence1";
            else if constexpr (PackedConfidence) return "Confidence1p";
            else if constexpr (Semantic == CodeSemantic::Confidence) return bits == 8 ? "Confidence8" : "Confidence16";
            else if constexpr (Semantic == CodeSemantic::ConfidenceFloat) return "Confidence32f";
            else if constexpr (Semantic == CodeSemantic::CoordinateC16)
                return source->descriptor.capture.content == GraphicsContentKind::Range
                    ? "Range code (C16)" : "Disparity code (C16)";
            else if constexpr (Semantic == CodeSemantic::CoordinateShort)
            {
                const auto depth = rows.value().bits;
                const bool range = source->descriptor.capture.content == GraphicsContentKind::Range;
                return range ? (depth == 8 ? "Range code (C8)" : depth == 10 ? "Range code (C10p)" : "Range code (C12p)")
                    : (depth == 8 ? "Disparity code (C8)" : depth == 10 ? "Disparity code (C10p)" : "Disparity code (C12p)");
            }
            else if constexpr (Semantic == CodeSemantic::CoordinateFloat)
                return source->descriptor.capture.content == GraphicsContentKind::Range
                    ? "Range code (C32f)" : "Disparity code (C32f)";
            else return source->descriptor.displayName;
        }();
        builder.addImage(imageId, std::move(image), displayName, source->descriptor.groupId);
        auto& descriptor = builder.content().images.back().descriptor;
        descriptor.capture = source->descriptor.capture;
        if constexpr (Semantic == CodeSemantic::Confidence || Semantic == CodeSemantic::ConfidenceFloat || PackedConfidence)
            descriptor.capture.content = GraphicsContentKind::Confidence;
        descriptor.derivedFromSources.push_back({source->descriptor.id, std::nullopt});
        if constexpr (ContinuousHighBit || ContinuousBayer || ContinuousBinary || PackedConfidence || Semantic != CodeSemantic::Mono)
        {
            // The projection has exactly the original's selected single-part
            // grid. An applicable original report describes the same logical
            // samples; keep it on the new independent image as its own report.
            if (const auto& report = source->descriptor.rasterCoverage; report)
            {
                const bool matchingPart = report->sourcePartIndex == 0U;
                const bool matchingComponent = !report->sourcePartIndex && original.layout.extent
                    && original.layout.extent->width == width && original.layout.extent->height == height;
                if (matchingPart || matchingComponent)
                    descriptor.rasterCoverage = GraphicsRasterCoverageReport{std::nullopt, report->coverage};
            }
        }
        return builder.publish();
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
}

} // namespace

bool canDeriveLowBitMonoView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false>(original));
}

bool canDeriveContinuousHighBitMonoView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false, true>(original));
}

bool canDeriveContinuousBinaryView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false, false, false, CodeSemantic::Mono, true>(original));
}

bool canDeriveConfidence1pView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false, false, false, CodeSemantic::Mono, false, true>(original));
}

bool canDeriveConfidence1View(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false, false, false, CodeSemantic::Confidence,
        false, false, true>(original));
}

bool canDeriveContinuousBayerView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false, false, true>(original));
}

bool canDeriveConfidenceView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false, false, false, CodeSemantic::Confidence>(original));
}

bool canDeriveConfidence32fView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false, false, false, CodeSemantic::ConfidenceFloat>(original));
}

bool canDeriveShortCoordinateCodeView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false, false, false, CodeSemantic::CoordinateShort>(original));
}

bool canDeriveC32fDiagnosticView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false, false, false, CodeSemantic::CoordinateFloat>(original));
}

bool canDeriveC16DiagnosticView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<false, false, false, CodeSemantic::CoordinateC16>(original));
}

bool canDeriveSignedMonoView(const GraphicsSampleComponent& original) noexcept
{
    return static_cast<bool>(describeSingleSampleSourceRows<true>(original));
}

GraphicsResult<GraphicsFrame> deriveLowBitMonoView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveContinuousHighBitMonoView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false, true>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveContinuousBinaryView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false, false, false, CodeSemantic::Mono, true>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveConfidence1pView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false, false, false, CodeSemantic::Mono, false, true>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveConfidence1View(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false, false, false, CodeSemantic::Confidence,
        false, false, true>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveContinuousBayerView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false, false, true>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveConfidenceView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false, false, false, CodeSemantic::Confidence>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveConfidence32fView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false, false, false, CodeSemantic::ConfidenceFloat>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveShortCoordinateCodeView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false, false, false, CodeSemantic::CoordinateShort>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveC32fDiagnosticView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false, false, false, CodeSemantic::CoordinateFloat>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveC16DiagnosticView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<false, false, false, CodeSemantic::CoordinateC16>(context, frame, sourceId, imageId);
}

GraphicsResult<GraphicsFrame> deriveSignedMonoView(GraphicsFrameContext& context,
    const GraphicsFrame& frame, std::string_view sourceId, std::string_view imageId)
{
    return deriveSingleSampleSourceRows<true>(context, frame, sourceId, imageId);
}

} // namespace GraphicsCpu
