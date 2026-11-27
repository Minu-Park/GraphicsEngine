#include "frameplane/GraphicsFrameWire.h"
#include "engine/GraphicsFrameBuilder.h"

#include <array>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <utility>

namespace GraphicsFrameWire {
void WireWriter::u8(std::uint8_t value) { output_.push_back(value); }
void WireWriter::u16(std::uint16_t value) { for (unsigned i = 0; i < 2; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i))); }
void WireWriter::u32(std::uint32_t value) { for (unsigned i = 0; i < 4; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i))); }
void WireWriter::u64(std::uint64_t value) { for (unsigned i = 0; i < 8; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i))); }
void WireWriter::i32(std::int32_t value) { u32(static_cast<std::uint32_t>(value)); }
void WireWriter::f64(double value) { static_assert(sizeof(value) == sizeof(std::uint64_t)); std::uint64_t bits; std::memcpy(&bits, &value, sizeof(bits)); u64(bits); }
void WireWriter::bytes(const void* data, std::size_t size) { if (size) { const auto* p = static_cast<const std::uint8_t*>(data); output_.insert(output_.end(), p, p + size); } }
WireError WireWriter::string(std::string_view value) { if (value.size() > kMaxStringBytes) return WireError::LimitExceeded; u32(static_cast<std::uint32_t>(value.size())); bytes(value.data(), value.size()); return WireError::None; }
bool isValidUtf8(const std::uint8_t* data, std::size_t size) noexcept {
    std::size_t i = 0;
    while (i < size) {
        const std::uint8_t b0 = data[i];
        if (b0 < 0x80U) { ++i; continue; }
        if (b0 >= 0xC2U && b0 <= 0xDFU) {
            if (i + 1 >= size || (data[i + 1] & 0xC0U) != 0x80U) return false;
            i += 2; continue;
        }
        if (b0 == 0xE0U) {
            if (i + 2 >= size || data[i + 1] < 0xA0U || data[i + 1] > 0xBFU || (data[i + 2] & 0xC0U) != 0x80U) return false;
            i += 3; continue;
        }
        if ((b0 >= 0xE1U && b0 <= 0xECU) || (b0 >= 0xEEU && b0 <= 0xEFU)) {
            if (i + 2 >= size || (data[i + 1] & 0xC0U) != 0x80U || (data[i + 2] & 0xC0U) != 0x80U) return false;
            i += 3; continue;
        }
        if (b0 == 0xEDU) {
            if (i + 2 >= size || data[i + 1] < 0x80U || data[i + 1] > 0x9FU || (data[i + 2] & 0xC0U) != 0x80U) return false;
            i += 3; continue;
        }
        if (b0 == 0xF0U) {
            if (i + 3 >= size || data[i + 1] < 0x90U || data[i + 1] > 0xBFU || (data[i + 2] & 0xC0U) != 0x80U || (data[i + 3] & 0xC0U) != 0x80U) return false;
            i += 4; continue;
        }
        if (b0 >= 0xF1U && b0 <= 0xF3U) {
            if (i + 3 >= size || (data[i + 1] & 0xC0U) != 0x80U || (data[i + 2] & 0xC0U) != 0x80U || (data[i + 3] & 0xC0U) != 0x80U) return false;
            i += 4; continue;
        }
        if (b0 == 0xF4U) {
            if (i + 3 >= size || data[i + 1] < 0x80U || data[i + 1] > 0x8FU || (data[i + 2] & 0xC0U) != 0x80U || (data[i + 3] & 0xC0U) != 0x80U) return false;
            i += 4; continue;
        }
        return false;
    }
    return true;
}

WireError WireReader::integer(std::uint64_t& value, std::size_t width) noexcept { if (width && !data_) return WireError::InvalidArgument; if (width > remaining()) return WireError::Truncated; std::uint64_t v = 0; for (std::size_t i = 0; i < width; ++i) v |= std::uint64_t(data_[position_ + i]) << (8 * i); position_ += width; value = v; return WireError::None; }
WireError WireReader::u8(std::uint8_t& value) noexcept { std::uint64_t v; auto e = integer(v, 1); if (e == WireError::None) value = static_cast<std::uint8_t>(v); return e; }
WireError WireReader::u16(std::uint16_t& value) noexcept { std::uint64_t v; auto e = integer(v, 2); if (e == WireError::None) value = static_cast<std::uint16_t>(v); return e; }
WireError WireReader::u32(std::uint32_t& value) noexcept { std::uint64_t v; auto e = integer(v, 4); if (e == WireError::None) value = static_cast<std::uint32_t>(v); return e; }
WireError WireReader::u64(std::uint64_t& value) noexcept { return integer(value, 8); }
WireError WireReader::i32(std::int32_t& value) noexcept { std::uint32_t v; auto e = u32(v); if (e == WireError::None) { static_assert(sizeof(v) == sizeof(value)); std::memcpy(&value, &v, sizeof(value)); } return e; }
WireError WireReader::f64(double& value) noexcept { std::uint64_t v; auto e = u64(v); if (e == WireError::None) std::memcpy(&value, &v, sizeof(value)); return e; }
WireError WireReader::bytes(void* output, std::size_t size) noexcept { if (size && !data_) return WireError::InvalidArgument; if (size > remaining()) return WireError::Truncated; if (size && !output) return WireError::InvalidArgument; if (size) std::memcpy(output, data_ + position_, size); position_ += size; return WireError::None; }
WireError WireReader::string(std::string& value) { auto saved = position_; std::uint32_t size; auto e = u32(size); if (e != WireError::None) return e; if (size > kMaxStringBytes) { position_ = saved; return WireError::LimitExceeded; } if (size > remaining()) { position_ = saved; return WireError::Truncated; } if (size && (!data_ || !isValidUtf8(data_ + position_, size))) { position_ = saved; return WireError::InvalidArgument; } if (size) value.assign(reinterpret_cast<const char*>(data_ + position_), size); else value.clear(); position_ += size; return WireError::None; }
WireError WireReader::subreader(std::size_t size, WireReader& out) noexcept { if (size && !data_) return WireError::InvalidArgument; if (size > remaining()) return WireError::Truncated; out = WireReader(data_ + position_, size); position_ += size; return WireError::None; }
WireError WireReader::checkCount(std::size_t count, std::size_t minElementBytes, std::size_t limit) const noexcept { if (!minElementBytes) return WireError::InvalidArgument; if (count > limit) return WireError::LimitExceeded; return count > remaining() / minElementBytes ? WireError::Truncated : WireError::None; }
}

namespace {
struct ImageFormatMapping {
    GraphicsImagePixelFormat engine;
    GraphicsFrameWire::ImageFormat wire;
};

constexpr std::array<ImageFormatMapping, GraphicsImagePixelFormatTable::kFormatCount> kImageFormatMappings = {{
    {GraphicsImagePixelFormat::Unknown, GraphicsFrameWire::ImageFormat::Unknown},
    {GraphicsImagePixelFormat::Mono8, GraphicsFrameWire::ImageFormat::Mono8},
    {GraphicsImagePixelFormat::Mono10Packed, GraphicsFrameWire::ImageFormat::Mono10Packed},
    {GraphicsImagePixelFormat::Mono12Packed, GraphicsFrameWire::ImageFormat::Mono12Packed},
    {GraphicsImagePixelFormat::Mono14Packed, GraphicsFrameWire::ImageFormat::Mono14Packed},
    {GraphicsImagePixelFormat::Mono16, GraphicsFrameWire::ImageFormat::Mono16},
    {GraphicsImagePixelFormat::Mono32, GraphicsFrameWire::ImageFormat::Mono32},
    {GraphicsImagePixelFormat::Binary, GraphicsFrameWire::ImageFormat::Binary},
    {GraphicsImagePixelFormat::RGB24, GraphicsFrameWire::ImageFormat::RGB24},
    {GraphicsImagePixelFormat::BGR24, GraphicsFrameWire::ImageFormat::BGR24},
    {GraphicsImagePixelFormat::YCbCr422_8, GraphicsFrameWire::ImageFormat::YCbCr422_8},
    {GraphicsImagePixelFormat::YCbCr422_8_CbYCrY, GraphicsFrameWire::ImageFormat::YCbCr422_8_CbYCrY},
    {GraphicsImagePixelFormat::RGBA32, GraphicsFrameWire::ImageFormat::RGBA32},
    {GraphicsImagePixelFormat::RGB30, GraphicsFrameWire::ImageFormat::RGB30},
    {GraphicsImagePixelFormat::RGB48, GraphicsFrameWire::ImageFormat::RGB48},
    {GraphicsImagePixelFormat::BGR48, GraphicsFrameWire::ImageFormat::BGR48},
    {GraphicsImagePixelFormat::RGB10Packed, GraphicsFrameWire::ImageFormat::RGB10Packed},
    {GraphicsImagePixelFormat::RGB12Packed, GraphicsFrameWire::ImageFormat::RGB12Packed},
    {GraphicsImagePixelFormat::RGB14Packed, GraphicsFrameWire::ImageFormat::RGB14Packed},
    {GraphicsImagePixelFormat::BGR10Packed, GraphicsFrameWire::ImageFormat::BGR10Packed},
    {GraphicsImagePixelFormat::BGR12Packed, GraphicsFrameWire::ImageFormat::BGR12Packed},
    {GraphicsImagePixelFormat::BGR14Packed, GraphicsFrameWire::ImageFormat::BGR14Packed},
    {GraphicsImagePixelFormat::RGBA10Packed, GraphicsFrameWire::ImageFormat::RGBA10Packed},
    {GraphicsImagePixelFormat::RGBA12Packed, GraphicsFrameWire::ImageFormat::RGBA12Packed},
    {GraphicsImagePixelFormat::RGBA14Packed, GraphicsFrameWire::ImageFormat::RGBA14Packed},
    {GraphicsImagePixelFormat::RGBA64, GraphicsFrameWire::ImageFormat::RGBA64},
    {GraphicsImagePixelFormat::BGRA32, GraphicsFrameWire::ImageFormat::BGRA32},
    {GraphicsImagePixelFormat::BGRA10Packed, GraphicsFrameWire::ImageFormat::BGRA10Packed},
    {GraphicsImagePixelFormat::BGRA12Packed, GraphicsFrameWire::ImageFormat::BGRA12Packed},
    {GraphicsImagePixelFormat::BGRA14Packed, GraphicsFrameWire::ImageFormat::BGRA14Packed},
    {GraphicsImagePixelFormat::BGRA64, GraphicsFrameWire::ImageFormat::BGRA64},
    {GraphicsImagePixelFormat::RGBX32, GraphicsFrameWire::ImageFormat::RGBX32},
    {GraphicsImagePixelFormat::RGBX10Packed, GraphicsFrameWire::ImageFormat::RGBX10Packed},
    {GraphicsImagePixelFormat::RGBX12Packed, GraphicsFrameWire::ImageFormat::RGBX12Packed},
    {GraphicsImagePixelFormat::RGBX14Packed, GraphicsFrameWire::ImageFormat::RGBX14Packed},
    {GraphicsImagePixelFormat::RGBX64, GraphicsFrameWire::ImageFormat::RGBX64},
    {GraphicsImagePixelFormat::BayerGR8, GraphicsFrameWire::ImageFormat::BayerGR8},
    {GraphicsImagePixelFormat::BayerGR10, GraphicsFrameWire::ImageFormat::BayerGR10},
    {GraphicsImagePixelFormat::BayerGR12, GraphicsFrameWire::ImageFormat::BayerGR12},
    {GraphicsImagePixelFormat::BayerGR14, GraphicsFrameWire::ImageFormat::BayerGR14},
    {GraphicsImagePixelFormat::BayerGR16, GraphicsFrameWire::ImageFormat::BayerGR16},
    {GraphicsImagePixelFormat::BayerRG8, GraphicsFrameWire::ImageFormat::BayerRG8},
    {GraphicsImagePixelFormat::BayerRG10, GraphicsFrameWire::ImageFormat::BayerRG10},
    {GraphicsImagePixelFormat::BayerRG12, GraphicsFrameWire::ImageFormat::BayerRG12},
    {GraphicsImagePixelFormat::BayerRG14, GraphicsFrameWire::ImageFormat::BayerRG14},
    {GraphicsImagePixelFormat::BayerRG16, GraphicsFrameWire::ImageFormat::BayerRG16},
    {GraphicsImagePixelFormat::BayerGB8, GraphicsFrameWire::ImageFormat::BayerGB8},
    {GraphicsImagePixelFormat::BayerGB10, GraphicsFrameWire::ImageFormat::BayerGB10},
    {GraphicsImagePixelFormat::BayerGB12, GraphicsFrameWire::ImageFormat::BayerGB12},
    {GraphicsImagePixelFormat::BayerGB14, GraphicsFrameWire::ImageFormat::BayerGB14},
    {GraphicsImagePixelFormat::BayerGB16, GraphicsFrameWire::ImageFormat::BayerGB16},
    {GraphicsImagePixelFormat::BayerBG8, GraphicsFrameWire::ImageFormat::BayerBG8},
    {GraphicsImagePixelFormat::BayerBG10, GraphicsFrameWire::ImageFormat::BayerBG10},
    {GraphicsImagePixelFormat::BayerBG12, GraphicsFrameWire::ImageFormat::BayerBG12},
    {GraphicsImagePixelFormat::BayerBG14, GraphicsFrameWire::ImageFormat::BayerBG14},
    {GraphicsImagePixelFormat::BayerBG16, GraphicsFrameWire::ImageFormat::BayerBG16},
    {GraphicsImagePixelFormat::BiColorRGBG8, GraphicsFrameWire::ImageFormat::BiColorRGBG8},
    {GraphicsImagePixelFormat::BiColorRGBG10, GraphicsFrameWire::ImageFormat::BiColorRGBG10},
    {GraphicsImagePixelFormat::BiColorRGBG12, GraphicsFrameWire::ImageFormat::BiColorRGBG12},
    {GraphicsImagePixelFormat::BiColorGRGB8, GraphicsFrameWire::ImageFormat::BiColorGRGB8},
    {GraphicsImagePixelFormat::BiColorGRGB10, GraphicsFrameWire::ImageFormat::BiColorGRGB10},
    {GraphicsImagePixelFormat::BiColorGRGB12, GraphicsFrameWire::ImageFormat::BiColorGRGB12},
    {GraphicsImagePixelFormat::BiColorBGRG8, GraphicsFrameWire::ImageFormat::BiColorBGRG8},
    {GraphicsImagePixelFormat::BiColorBGRG10, GraphicsFrameWire::ImageFormat::BiColorBGRG10},
    {GraphicsImagePixelFormat::BiColorBGRG12, GraphicsFrameWire::ImageFormat::BiColorBGRG12},
    {GraphicsImagePixelFormat::BiColorGBGR8, GraphicsFrameWire::ImageFormat::BiColorGBGR8},
    {GraphicsImagePixelFormat::BiColorGBGR10, GraphicsFrameWire::ImageFormat::BiColorGBGR10},
    {GraphicsImagePixelFormat::BiColorGBGR12, GraphicsFrameWire::ImageFormat::BiColorGBGR12},
    {GraphicsImagePixelFormat::Raw, GraphicsFrameWire::ImageFormat::Raw},
    {GraphicsImagePixelFormat::Jpeg, GraphicsFrameWire::ImageFormat::Jpeg},
    {GraphicsImagePixelFormat::Mono32Signed, GraphicsFrameWire::ImageFormat::Mono32Signed},
    {GraphicsImagePixelFormat::Mono32Float, GraphicsFrameWire::ImageFormat::Mono32Float},
}};
static_assert(kImageFormatMappings.size() == GraphicsImagePixelFormatTable::kFormatCount);

std::uint32_t wireImageFormat(GraphicsImagePixelFormat format) noexcept {
    for (const auto& entry : kImageFormatMappings) {
        if (entry.engine == format) return static_cast<std::uint32_t>(entry.wire);
    }
    return 0;
}

bool engineImageFormat(std::uint32_t code, GraphicsImagePixelFormat& out) noexcept {
    for (const auto& entry : kImageFormatMappings) {
        if (static_cast<std::uint32_t>(entry.wire) == code) { out = entry.engine; return true; }
    }
    return false;
}
std::size_t stringBytes(const std::string& s) { return 4 + s.size(); }
bool validString(const std::string& s) { return s.size() <= GraphicsFrameWire::kMaxStringBytes; }
std::size_t descriptorBytes(const MeasurementFieldDescriptor& d) { return stringBytes(d.id) + stringBytes(d.displayName) + stringBytes(d.unitSymbol) + 8; }
bool validDescriptor(const MeasurementFieldDescriptor& d) { return validString(d.id) && validString(d.displayName) && validString(d.unitSymbol) && static_cast<unsigned>(d.domain) <= 4 && static_cast<unsigned>(d.sampleKind) <= 3; }
void writeDescriptor(GraphicsFrameWire::WireWriter& w, const MeasurementFieldDescriptor& d) { w.string(d.id); w.string(d.displayName); w.string(d.unitSymbol); w.u16(static_cast<std::uint16_t>(d.domain) + 1); w.u16(static_cast<std::uint16_t>(d.sampleKind) + 1); w.u32(d.bitsPerSample); }
template<class F> void rangeSpans(const RangeFrame& p, F&& f) {
    using R = GraphicsFrameWire::SpanRole;
    f(R::Z, p.zValues); f(R::X, p.xValues); f(R::Y, p.yValues); f(R::RangeValidity, p.validMask); f(R::IntensityValidity, p.intensityValidMask); f(R::ConfidenceValidity, p.confidenceValidMask); f(R::Intensity, p.intensity); f(R::Confidence, p.confidence); f(R::RawRange, p.rangeRaw); f(R::RawIntensity, p.intensityRaw); f(R::RawConfidence, p.confidenceRaw); f(R::RGB, p.rgb);
}
template<class F> void geometrySpans(const PointCloudData& p, F&& f) {
    using R = GraphicsFrameWire::SpanRole; f(R::XYZ, 0, p.xyz); f(R::RGB, 0, p.rgb);
    for (std::size_t i = 0; i < p.scalarFields.size(); ++i) f(R::Field, i, p.scalarFields[i].values);
}
template<class F> void geometrySpans(const SurfaceMeshData& p, F&& f) {
    using R = GraphicsFrameWire::SpanRole; f(R::XYZ, 0, p.xyz); f(R::Triangles, 0, p.triangles); f(R::SurfaceScalars, 0, p.scalars); f(R::RGB, 0, p.rgb);
    for (std::size_t i = 0; i < p.scalarFields.size(); ++i) f(R::Field, i, p.scalarFields[i].values);
}
std::size_t resourceCommonBytes(const GraphicsResourceDescriptor& d, bool view) { return 20 + stringBytes(d.id) + stringBytes(d.displayName) + stringBytes(d.groupId) + stringBytes(d.registeredResourceId) + stringBytes(d.sourceGridResourceId) + (view ? 60 : 0); }
bool validResourceStrings(const GraphicsResourceDescriptor& d) { return validString(d.id) && validString(d.displayName) && validString(d.groupId) && validString(d.registeredResourceId) && validString(d.sourceGridResourceId); }

}
GraphicsResult<std::size_t> encodeGraphicsFrameBody(const GraphicsFrame& frame, const GraphicsWireStorageResolver& resolver, GraphicsFrameWire::WireWriter& w)
{
    using namespace GraphicsFrameWire;
    if (!frame.isValid() || frame.images().size() + frame.ranges().size() + frame.pointClouds().size() + frame.surfaces().size() > kMaxResources) return GraphicsFrameError::InvalidInput;
    const auto& meta = frame.metadata();
    if (!validString(meta.sourceName) || !validString(meta.cohortId) || !validString(meta.frameId)) return GraphicsFrameError::Capacity;
    std::array<GraphicsWireStorageRef, 64> inlineRefs{};
    std::vector<GraphicsWireStorageRef> overflowRefs;
    const std::size_t approxResources = frame.images().size() + frame.ranges().size()
        + frame.pointClouds().size() + frame.surfaces().size();
    if (approxResources > inlineRefs.size()) overflowRefs.reserve(approxResources - inlineRefs.size());
    std::size_t refCount = 0;
    std::size_t size = 20 + stringBytes(meta.sourceName) + stringBytes(meta.cohortId) + stringBytes(meta.frameId);
    for (const auto& image : frame.images()) {
        const auto& d = image.descriptor;
        if (!validString(d.id) || !validString(d.displayName) || !validString(d.groupId) || !validString(d.registeredResourceId) || !validString(d.sourceGridResourceId) || !wireImageFormat(image.payload.pixelFormat)) return GraphicsFrameError::InvalidInput;
        auto ref = resolver.resolve(image.payload.pixels.data(), image.payload.pixels.size(), 1);
        if (!ref) return ref.error();
        if (ref.value().storageIndex >= kMaxStorageRefs) return GraphicsFrameError::InvalidInput;
        if (refCount < inlineRefs.size()) inlineRefs[refCount] = ref.value();
        else overflowRefs.push_back(ref.value());
        ++refCount;
        size += 20 + stringBytes(d.id) + stringBytes(d.displayName) + stringBytes(d.groupId) + stringBytes(d.registeredResourceId) + stringBytes(d.sourceGridResourceId) + (image.initialView ? 60 : 0) + 36 + 24;
    }
    for (const auto& range : frame.ranges()) {
        const auto& d = range.descriptor; const auto& p = range.payload;
        if (!validResourceStrings(d) || !validString(p.sensorType) || !validString(p.frameId) || !validDescriptor(p.rangeField) || !validDescriptor(p.intensityField) || !validDescriptor(p.confidenceField) || static_cast<unsigned>(p.lengthUnit) > 3 || static_cast<unsigned>(p.xyCoordinateMode) > 2) return GraphicsFrameError::InvalidInput;
        GraphicsFrameError error = GraphicsFrameError::None; std::size_t count = 0;
        rangeSpans(p, [&](SpanRole, const auto& span) {
            if (span.empty() || error != GraphicsFrameError::None) return;
            using T = std::remove_cv_t<std::remove_pointer_t<decltype(span.data())>>;
            if (span.size() > (std::numeric_limits<std::size_t>::max)() / sizeof(T)) { error = GraphicsFrameError::Capacity; return; }
            auto ref = resolver.resolve(span.data(), span.size() * sizeof(T), alignof(T));
            if (!ref) { error = ref.error(); return; }
            if (ref.value().storageIndex >= kMaxStorageRefs) { error = GraphicsFrameError::InvalidInput; return; }
            if (refCount < inlineRefs.size()) inlineRefs[refCount] = ref.value(); else overflowRefs.push_back(ref.value());
            ++refCount; ++count;
        });
        if (error != GraphicsFrameError::None) return error;
        size += resourceCommonBytes(d, range.initialView.has_value()) + 64 + stringBytes(p.sensorType) + stringBytes(p.frameId) + descriptorBytes(p.rangeField) + descriptorBytes(p.intensityField) + descriptorBytes(p.confidenceField) + count * 24;
    }
    auto sizeGeometry = [&](const auto& resource) -> GraphicsFrameError {
        const auto& p = resource.payload;
        if (!validResourceStrings(resource.descriptor) || static_cast<unsigned>(p.coordinateUnit) > 3 || p.scalarFields.size() > kMaxSpans) return GraphicsFrameError::InvalidInput;
        std::size_t scalarBytes = 0;
        for (const auto& field : p.scalarFields) { if (!validString(field.name) || !validDescriptor(field.descriptor)) return GraphicsFrameError::InvalidInput; scalarBytes += stringBytes(field.name) + descriptorBytes(field.descriptor); }
        GraphicsFrameError error = GraphicsFrameError::None; std::size_t count = 0;
        geometrySpans(p, [&](SpanRole, std::size_t, const auto& span) {
            if (span.empty() || error != GraphicsFrameError::None) return;
            using T = std::remove_cv_t<std::remove_pointer_t<decltype(span.data())>>;
            if (span.size() > (std::numeric_limits<std::size_t>::max)() / sizeof(T)) { error = GraphicsFrameError::Capacity; return; }
            auto ref = resolver.resolve(span.data(), span.size() * sizeof(T), alignof(T));
            if (!ref) { error = ref.error(); return; }
            if (ref.value().storageIndex >= kMaxStorageRefs) { error = GraphicsFrameError::InvalidInput; return; }
            if (refCount < inlineRefs.size()) inlineRefs[refCount] = ref.value(); else overflowRefs.push_back(ref.value());
            ++refCount; ++count;
        });
        if (error != GraphicsFrameError::None) return error;
        size += resourceCommonBytes(resource.descriptor, resource.initialView.has_value()) + 4 + scalarBytes + 24 * count;
        return GraphicsFrameError::None;
    };
    for (const auto& resource : frame.pointClouds()) { auto error = sizeGeometry(resource); if (error != GraphicsFrameError::None) return error; }
    for (const auto& resource : frame.surfaces()) { auto error = sizeGeometry(resource); if (error != GraphicsFrameError::None) return error; }
    if (refCount > kMaxSpans) return GraphicsFrameError::Capacity;
    if (size > (std::numeric_limits<std::size_t>::max)() - w.size()) return GraphicsFrameError::Capacity;
    const auto start = w.size(); w.reserve(start + size);
    w.u32(static_cast<std::uint32_t>(frame.images().size() + frame.ranges().size() + frame.pointClouds().size() + frame.surfaces().size())); w.u32(meta.loadedFromFile ? 1 : 0); w.u64(meta.frameIndex); w.u32(static_cast<std::uint32_t>(meta.primaryFileComponent));
    w.string(meta.sourceName); w.string(meta.cohortId); w.string(meta.frameId);
    refCount = 0;
    for (const auto& image : frame.images()) {
        const auto& d = image.descriptor; const auto& p = image.payload;
        const auto& ref = refCount < inlineRefs.size() ? inlineRefs[refCount] : overflowRefs[refCount - inlineRefs.size()];
        ++refCount;
        const auto resourceBytes = 20 + stringBytes(d.id) + stringBytes(d.displayName) + stringBytes(d.groupId) + stringBytes(d.registeredResourceId) + stringBytes(d.sourceGridResourceId) + (image.initialView ? 60 : 0) + 36 + 24;
        w.u16(static_cast<std::uint16_t>(ResourceKind::Image)); w.u16(image.initialView ? 1 : 0); w.u32(static_cast<std::uint32_t>(resourceBytes)); w.u32(1); w.u32(0); w.u32(static_cast<std::uint32_t>(d.registration));
        w.string(d.id); w.string(d.displayName); w.string(d.groupId); w.string(d.registeredResourceId); w.string(d.sourceGridResourceId);
        if (image.initialView) { for (auto v : image.initialView->lookDirection) w.f64(v); for (auto v : image.initialView->viewUp) w.f64(v); w.f64(image.initialView->distanceScale); w.u32(image.initialView->parallelProjection ? 1 : 0); }
        w.u32(static_cast<std::uint32_t>(p.width)); w.u32(static_cast<std::uint32_t>(p.height)); w.u32(static_cast<std::uint32_t>(p.stride)); w.i32(p.bitsPerPixel); w.i32(p.sourceFormat); w.u32(wireImageFormat(p.pixelFormat)); w.u8(static_cast<std::uint8_t>(p.bitAlignment)); w.u8(p.declaredMonoSourceBits); w.u16(0); w.u64(p.frameSequence);
        w.u16(static_cast<std::uint16_t>(SpanRole::Pixels)); w.u16(0); w.u32(ref.storageIndex); w.u64(ref.byteOffset); w.u64(p.pixels.size());
    }
    for (const auto& range : frame.ranges()) {
        const auto& d = range.descriptor; const auto& p = range.payload;
        std::size_t count = 0; rangeSpans(p, [&](SpanRole, const auto& span) { if (!span.empty()) ++count; });
        const auto resourceBytes = resourceCommonBytes(d, range.initialView.has_value()) + 64 + stringBytes(p.sensorType) + stringBytes(p.frameId) + descriptorBytes(p.rangeField) + descriptorBytes(p.intensityField) + descriptorBytes(p.confidenceField) + count * 24;
        w.u16(static_cast<std::uint16_t>(ResourceKind::Range)); w.u16(range.initialView ? 1 : 0); w.u32(static_cast<std::uint32_t>(resourceBytes)); w.u32(static_cast<std::uint32_t>(count)); w.u32(0); w.u32(static_cast<std::uint32_t>(d.registration));
        w.string(d.id); w.string(d.displayName); w.string(d.groupId); w.string(d.registeredResourceId); w.string(d.sourceGridResourceId);
        if (range.initialView) { for (auto v : range.initialView->lookDirection) w.f64(v); for (auto v : range.initialView->viewUp) w.f64(v); w.f64(range.initialView->distanceScale); w.u32(range.initialView->parallelProjection ? 1 : 0); }
        w.u32(static_cast<std::uint32_t>(p.width)); w.u32(static_cast<std::uint32_t>(p.height)); w.u16(static_cast<std::uint16_t>(p.lengthUnit) + 1); w.u16(static_cast<std::uint16_t>(p.xyCoordinateMode) + 1); w.u8(p.rangeBits); w.u8(p.intensityBits); w.u8(p.confidenceBits); w.u8(0);
        w.f64(p.xScale); w.f64(p.yScale); w.f64(p.zScale); w.f64(p.xOffset); w.f64(p.yOffset); w.f64(p.zOffset); w.string(p.sensorType); w.string(p.frameId); writeDescriptor(w, p.rangeField); writeDescriptor(w, p.intensityField); writeDescriptor(w, p.confidenceField);
        rangeSpans(p, [&](SpanRole role, const auto& span) { if (span.empty()) return; const auto& ref = refCount < inlineRefs.size() ? inlineRefs[refCount] : overflowRefs[refCount - inlineRefs.size()]; ++refCount; w.u16(static_cast<std::uint16_t>(role)); w.u16(0); w.u32(ref.storageIndex); w.u64(ref.byteOffset); w.u64(span.size()); });
    }
    auto writeGeometry = [&](const auto& resource, ResourceKind kind) {
        const auto& d = resource.descriptor; const auto& p = resource.payload;
        std::size_t count = 0, scalarBytes = 0;
        geometrySpans(p, [&](SpanRole, std::size_t, const auto& span) { if (!span.empty()) ++count; });
        for (const auto& field : p.scalarFields) scalarBytes += stringBytes(field.name) + descriptorBytes(field.descriptor);
        const auto resourceBytes = resourceCommonBytes(d, resource.initialView.has_value()) + 4 + scalarBytes + 24 * count;
        w.u16(static_cast<std::uint16_t>(kind)); w.u16(resource.initialView ? 1 : 0); w.u32(static_cast<std::uint32_t>(resourceBytes)); w.u32(static_cast<std::uint32_t>(count)); w.u32(static_cast<std::uint32_t>(p.scalarFields.size())); w.u32(static_cast<std::uint32_t>(d.registration));
        w.string(d.id); w.string(d.displayName); w.string(d.groupId); w.string(d.registeredResourceId); w.string(d.sourceGridResourceId);
        if (resource.initialView) { for (auto v : resource.initialView->lookDirection) w.f64(v); for (auto v : resource.initialView->viewUp) w.f64(v); w.f64(resource.initialView->distanceScale); w.u32(resource.initialView->parallelProjection ? 1 : 0); }
        w.u16(static_cast<std::uint16_t>(p.coordinateUnit) + 1); w.u16(0);
        for (const auto& field : p.scalarFields) { w.string(field.name); writeDescriptor(w, field.descriptor); }
        geometrySpans(p, [&](SpanRole role, std::size_t index, const auto& span) { if (span.empty()) return; const auto& ref = refCount < inlineRefs.size() ? inlineRefs[refCount] : overflowRefs[refCount - inlineRefs.size()]; ++refCount; w.u16(static_cast<std::uint16_t>(role)); w.u16(static_cast<std::uint16_t>(index)); w.u32(ref.storageIndex); w.u64(ref.byteOffset); w.u64(span.size()); });
    };
    for (const auto& resource : frame.pointClouds()) writeGeometry(resource, ResourceKind::PointCloud);
    for (const auto& resource : frame.surfaces()) writeGeometry(resource, ResourceKind::Surface);
    return w.size() - start;
}

namespace {
using namespace GraphicsFrameWire;

struct SpanRow {
    std::uint16_t role = 0;
    std::uint16_t roleIndex = 0;
    std::uint32_t storageIndex = 0;
    std::uint64_t byteOffset = 0;
    std::uint64_t elementCount = 0;
};

GraphicsFrameError toFrameError(WireError error) noexcept {
    switch (error) {
    case WireError::None: return GraphicsFrameError::None;
    case WireError::LimitExceeded: return GraphicsFrameError::Capacity;
    case WireError::Truncated:
    case WireError::InvalidArgument: return GraphicsFrameError::InvalidInput;
    }
    return GraphicsFrameError::InvalidInput;
}

bool checkedMulSize(std::size_t a, std::size_t b, std::size_t& out) noexcept {
    if (a != 0U && b > (std::numeric_limits<std::size_t>::max)() / a) return false;
    out = a * b;
    return true;
}

bool checkedSpanBytes(std::uint64_t elementCount, std::size_t elemSize, std::uint64_t byteOffset, std::uint64_t& outBytes) noexcept {
    if (elementCount == 0U) return false;
    if (elementCount > (std::numeric_limits<std::size_t>::max)() / elemSize) return false;
    if (elementCount > (std::numeric_limits<std::uint64_t>::max)() / elemSize) return false;
    outBytes = elementCount * static_cast<std::uint64_t>(elemSize);
    return byteOffset <= (std::numeric_limits<std::uint64_t>::max)() - outBytes;
}

template<class T>
GraphicsResult<GraphicsSpan<T>> importTypedSpan(const GraphicsWireSpanImporter& importer, const SpanRow& row) noexcept {
    std::uint64_t byteCount = 0;
    if (!checkedSpanBytes(row.elementCount, sizeof(T), row.byteOffset, byteCount)) return GraphicsFrameError::InvalidInput;
    auto imported = importer.import(row.storageIndex, row.byteOffset, byteCount, alignof(T));
    if (!imported) return imported.error();
    if (imported.value().data() == nullptr || imported.value().size() < byteCount) return GraphicsFrameError::InvalidInput;
    return GraphicsFrameBuilder::slice<T>(imported.value(), 0U, static_cast<std::size_t>(row.elementCount));
}

bool decodeLengthUnit(std::uint16_t code, GraphicsLengthUnit& out) noexcept {
    if (code < 1U || code > 4U) return false;
    out = static_cast<GraphicsLengthUnit>(code - 1U);
    return true;
}

bool decodeXYMode(std::uint16_t code, RangeFrameXYCoordinateMode& out) noexcept {
    if (code < 1U || code > 3U) return false;
    out = static_cast<RangeFrameXYCoordinateMode>(code - 1U);
    return true;
}

bool decodeRegistration(std::uint32_t code, GraphicsImageRegistration& out) noexcept {
    if (code > static_cast<std::uint32_t>(GraphicsImageRegistration::RangeRegisteredToImage)) return false;
    out = static_cast<GraphicsImageRegistration>(code);
    return true;
}

bool decodeBitAlignment(std::uint8_t code, GraphicsImageBitAlignment& out) noexcept {
    if (code > static_cast<std::uint8_t>(GraphicsImageBitAlignment::MostSignificant)) return false;
    out = static_cast<GraphicsImageBitAlignment>(code);
    return true;
}

GraphicsFrameError readDescriptor(WireReader& r, MeasurementFieldDescriptor& d) {
    std::uint16_t domain = 0, sampleKind = 0;
    std::uint32_t bitsPerSample = 0;
    WireError e = r.string(d.id);
    if (e == WireError::None) e = r.string(d.displayName);
    if (e == WireError::None) e = r.string(d.unitSymbol);
    if (e == WireError::None) e = r.u16(domain);
    if (e == WireError::None) e = r.u16(sampleKind);
    if (e == WireError::None) e = r.u32(bitsPerSample);
    if (e != WireError::None) return toFrameError(e);
    if (domain < 1U || domain > 5U || sampleKind < 1U || sampleKind > 4U
        || bitsPerSample > (std::numeric_limits<std::uint8_t>::max)()) {
        return GraphicsFrameError::InvalidInput;
    }
    d.domain = static_cast<MeasurementValueDomain>(domain - 1U);
    d.sampleKind = static_cast<MeasurementSampleKind>(sampleKind - 1U);
    d.bitsPerSample = static_cast<std::uint8_t>(bitsPerSample);
    return GraphicsFrameError::None;
}

GraphicsFrameError readInitialView(WireReader& r, std::optional<InitialView3D>& out) {
    InitialView3D view;
    WireError e = WireError::None;
    for (double& v : view.lookDirection) { if ((e = r.f64(v)) != WireError::None) return toFrameError(e); }
    for (double& v : view.viewUp) { if ((e = r.f64(v)) != WireError::None) return toFrameError(e); }
    std::uint32_t parallel = 0;
    if ((e = r.f64(view.distanceScale)) != WireError::None) return toFrameError(e);
    if ((e = r.u32(parallel)) != WireError::None) return toFrameError(e);
    if (parallel > 1U) return GraphicsFrameError::InvalidInput;
    view.parallelProjection = parallel != 0U;
    out = view;
    return GraphicsFrameError::None;
}

GraphicsFrameError readSpanRow(WireReader& r, SpanRow& row) noexcept {
    WireError e = r.u16(row.role);
    if (e == WireError::None) e = r.u16(row.roleIndex);
    if (e == WireError::None) e = r.u32(row.storageIndex);
    if (e == WireError::None) e = r.u64(row.byteOffset);
    if (e == WireError::None) e = r.u64(row.elementCount);
    if (e != WireError::None) return toFrameError(e);
    if (row.storageIndex >= kMaxStorageRefs) return GraphicsFrameError::InvalidInput;
    return GraphicsFrameError::None;
}

GraphicsFrameError readCommonResource(WireReader& r, ResourceKind kind, bool hasInitialView,
                                        std::uint32_t registrationCode, GraphicsResourceDescriptor& desc,
                                        std::optional<InitialView3D>& initialView) {
    if (!decodeRegistration(registrationCode, desc.registration)) return GraphicsFrameError::InvalidInput;
    WireError e = r.string(desc.id);
    if (e == WireError::None) e = r.string(desc.displayName);
    if (e == WireError::None) e = r.string(desc.groupId);
    if (e == WireError::None) e = r.string(desc.registeredResourceId);
    if (e == WireError::None) e = r.string(desc.sourceGridResourceId);
    if (e != WireError::None) return toFrameError(e);
    if (desc.id.empty()) return GraphicsFrameError::InvalidInput;
    if (kind != ResourceKind::Image
        && (desc.registration != GraphicsImageRegistration::Unspecified || !desc.registeredResourceId.empty())) {
        return GraphicsFrameError::InvalidInput;
    }
    if ((kind == ResourceKind::Image || kind == ResourceKind::Range) && !desc.sourceGridResourceId.empty()) {
        return GraphicsFrameError::InvalidInput;
    }
    if (hasInitialView) {
        const auto viewErr = readInitialView(r, initialView);
        if (viewErr != GraphicsFrameError::None) return viewErr;
    }
    return GraphicsFrameError::None;
}

GraphicsFrameError decodeImageResource(WireReader& rr, std::uint32_t spanCount, std::uint32_t scalarCount,
                                       GraphicsResourceDescriptor desc, std::optional<InitialView3D> initialView,
                                       const GraphicsWireSpanImporter& importer,
                                       std::vector<GraphicsImageResource>& target) {
    if (scalarCount != 0U || spanCount != 1U) return GraphicsFrameError::InvalidInput;
    std::uint32_t width = 0, height = 0, stride = 0, formatCode = 0;
    std::int32_t bitsPerPixel = 0, sourceFormat = 0;
    std::uint8_t bitAlignmentCode = 0, declaredMonoSourceBits = 0;
    std::uint16_t reserved = 0;
    std::uint64_t frameSequence = 0;
    WireError e = rr.u32(width);
    if (e == WireError::None) e = rr.u32(height);
    if (e == WireError::None) e = rr.u32(stride);
    if (e == WireError::None) e = rr.i32(bitsPerPixel);
    if (e == WireError::None) e = rr.i32(sourceFormat);
    if (e == WireError::None) e = rr.u32(formatCode);
    if (e == WireError::None) e = rr.u8(bitAlignmentCode);
    if (e == WireError::None) e = rr.u8(declaredMonoSourceBits);
    if (e == WireError::None) e = rr.u16(reserved);
    if (e == WireError::None) e = rr.u64(frameSequence);
    if (e != WireError::None) return toFrameError(e);

    SpanRow row;
    const auto rowErr = readSpanRow(rr, row);
    if (rowErr != GraphicsFrameError::None) return rowErr;
    if (rr.remaining() != 0U || reserved != 0U) return GraphicsFrameError::InvalidInput;

    constexpr auto intMax = static_cast<std::uint32_t>((std::numeric_limits<int>::max)());
    if (width == 0U || width > intMax || height == 0U || height > intMax || stride == 0U || stride > intMax) {
        return GraphicsFrameError::InvalidInput;
    }
    GraphicsImagePixelFormat pixelFormat = GraphicsImagePixelFormat::Unknown;
    GraphicsImageBitAlignment bitAlignment = GraphicsImageBitAlignment::Packed;
    if (!engineImageFormat(formatCode, pixelFormat) || !decodeBitAlignment(bitAlignmentCode, bitAlignment)) {
        return GraphicsFrameError::InvalidInput;
    }
    if (row.role != static_cast<std::uint16_t>(SpanRole::Pixels) || row.roleIndex != 0U || row.elementCount == 0U
        || row.elementCount > (std::numeric_limits<std::size_t>::max)()) {
        return GraphicsFrameError::InvalidInput;
    }
    if (!GraphicsImageValidation::hasValidLayout(pixelFormat, static_cast<int>(width), static_cast<int>(height),
                                                 static_cast<int>(stride), static_cast<std::size_t>(row.elementCount))) {
        return GraphicsFrameError::InvalidInput;
    }

    auto pixels = importTypedSpan<std::uint8_t>(importer, row);
    if (!pixels) return pixels.error();

    GraphicsImage image;
    image.pixels = std::move(pixels).value();
    image.width = static_cast<int>(width);
    image.height = static_cast<int>(height);
    image.stride = static_cast<int>(stride);
    image.bitsPerPixel = static_cast<int>(bitsPerPixel);
    image.declaredMonoSourceBits = declaredMonoSourceBits;
    image.sourceFormat = static_cast<int>(sourceFormat);
    image.pixelFormat = pixelFormat;
    image.bitAlignment = bitAlignment;
    image.frameSequence = frameSequence;
    if (!image.isValid()) return GraphicsFrameError::InvalidInput;
    target.push_back({std::move(desc), std::move(image), std::move(initialView)});
    return GraphicsFrameError::None;
}

GraphicsFrameError decodeRangeResource(WireReader& rr, std::uint32_t spanCount, std::uint32_t scalarCount,
                                       GraphicsResourceDescriptor desc, std::optional<InitialView3D> initialView,
                                       const GraphicsWireSpanImporter& importer,
                                       std::vector<GraphicsRangeResource>& target) {
    if (scalarCount != 0U || spanCount == 0U || spanCount > 12U) return GraphicsFrameError::InvalidInput;
    std::uint32_t width = 0, height = 0;
    std::uint16_t lengthUnitCode = 0, xyModeCode = 0;
    std::uint8_t reserved = 0;
    RangeFrame range;
    WireError e = rr.u32(width);
    if (e == WireError::None) e = rr.u32(height);
    if (e == WireError::None) e = rr.u16(lengthUnitCode);
    if (e == WireError::None) e = rr.u16(xyModeCode);
    if (e == WireError::None) e = rr.u8(range.rangeBits);
    if (e == WireError::None) e = rr.u8(range.intensityBits);
    if (e == WireError::None) e = rr.u8(range.confidenceBits);
    if (e == WireError::None) e = rr.u8(reserved);
    if (e == WireError::None) e = rr.f64(range.xScale);
    if (e == WireError::None) e = rr.f64(range.yScale);
    if (e == WireError::None) e = rr.f64(range.zScale);
    if (e == WireError::None) e = rr.f64(range.xOffset);
    if (e == WireError::None) e = rr.f64(range.yOffset);
    if (e == WireError::None) e = rr.f64(range.zOffset);
    if (e == WireError::None) e = rr.string(range.sensorType);
    if (e == WireError::None) e = rr.string(range.frameId);
    if (e != WireError::None) return toFrameError(e);

    GraphicsFrameError err = readDescriptor(rr, range.rangeField);
    if (err == GraphicsFrameError::None) err = readDescriptor(rr, range.intensityField);
    if (err == GraphicsFrameError::None) err = readDescriptor(rr, range.confidenceField);
    if (err != GraphicsFrameError::None) return err;

    const auto countErr = rr.checkCount(spanCount, 24U, 12U);
    if (countErr != WireError::None) return toFrameError(countErr);
    if (rr.remaining() != static_cast<std::size_t>(spanCount) * 24U || reserved != 0U) {
        return GraphicsFrameError::InvalidInput;
    }

    constexpr auto intMax = static_cast<std::uint32_t>((std::numeric_limits<int>::max)());
    if (width == 0U || width > intMax || height == 0U || height > intMax) return GraphicsFrameError::InvalidInput;
    std::size_t expected = 0;
    if (!checkedMulSize(static_cast<std::size_t>(width), static_cast<std::size_t>(height), expected)) {
        return GraphicsFrameError::InvalidInput;
    }
    if (!decodeLengthUnit(lengthUnitCode, range.lengthUnit) || !decodeXYMode(xyModeCode, range.xyCoordinateMode)) {
        return GraphicsFrameError::InvalidInput;
    }
    range.width = static_cast<int>(width);
    range.height = static_cast<int>(height);

    std::array<SpanRow, 12> rows{};
    std::uint32_t seenRolesMask = 0;
    for (std::uint32_t i = 0; i < spanCount; ++i) {
        if ((err = readSpanRow(rr, rows[i])) != GraphicsFrameError::None) return err;
        const auto& row = rows[i];
        if (row.roleIndex != 0U) return GraphicsFrameError::InvalidInput;
        std::size_t expectedCount = expected;
        std::size_t elemSize = 0;
        std::uint32_t bit = 0;
        switch (static_cast<SpanRole>(row.role)) {
        case SpanRole::Z: bit = 1U << 0U; elemSize = sizeof(float); break;
        case SpanRole::X: bit = 1U << 1U; elemSize = sizeof(float); break;
        case SpanRole::Y: bit = 1U << 2U; elemSize = sizeof(float); break;
        case SpanRole::RangeValidity: bit = 1U << 3U; elemSize = sizeof(std::uint8_t); break;
        case SpanRole::IntensityValidity: bit = 1U << 4U; elemSize = sizeof(std::uint8_t); break;
        case SpanRole::ConfidenceValidity: bit = 1U << 5U; elemSize = sizeof(std::uint8_t); break;
        case SpanRole::Intensity: bit = 1U << 6U; elemSize = sizeof(float); break;
        case SpanRole::Confidence: bit = 1U << 7U; elemSize = sizeof(float); break;
        case SpanRole::RawRange: bit = 1U << 8U; elemSize = sizeof(std::uint16_t); break;
        case SpanRole::RawIntensity: bit = 1U << 9U; elemSize = sizeof(std::uint16_t); break;
        case SpanRole::RawConfidence: bit = 1U << 10U; elemSize = sizeof(std::uint16_t); break;
        case SpanRole::RGB:
            bit = 1U << 11U;
            elemSize = sizeof(std::uint8_t);
            if (!checkedMulSize(expected, 3U, expectedCount)) return GraphicsFrameError::InvalidInput;
            break;
        default: return GraphicsFrameError::InvalidInput;
        }
        if ((seenRolesMask & bit) != 0U) return GraphicsFrameError::InvalidInput;
        seenRolesMask |= bit;
        std::uint64_t byteCount = 0;
        if (row.elementCount != expectedCount || !checkedSpanBytes(row.elementCount, elemSize, row.byteOffset, byteCount)) {
            return GraphicsFrameError::InvalidInput;
        }
    }
    const bool hasZ = (seenRolesMask & (1U << 0U)) != 0U;
    const bool hasX = (seenRolesMask & (1U << 1U)) != 0U;
    const bool hasY = (seenRolesMask & (1U << 2U)) != 0U;
    if (!hasZ || hasX != hasY) return GraphicsFrameError::InvalidInput;

    for (std::uint32_t i = 0; i < spanCount; ++i) {
        const auto& row = rows[i];
        const auto assign = [&](auto& target) -> GraphicsFrameError {
            using SpanType = std::remove_reference_t<decltype(target)>;
            using Elem = typename SpanType::value_type;
            auto span = importTypedSpan<Elem>(importer, row);
            if (!span) return span.error();
            target = std::move(span).value();
            return GraphicsFrameError::None;
        };
        switch (static_cast<SpanRole>(row.role)) {
        case SpanRole::Z: err = assign(range.zValues); break;
        case SpanRole::X: err = assign(range.xValues); break;
        case SpanRole::Y: err = assign(range.yValues); break;
        case SpanRole::RangeValidity: err = assign(range.validMask); break;
        case SpanRole::IntensityValidity: err = assign(range.intensityValidMask); break;
        case SpanRole::ConfidenceValidity: err = assign(range.confidenceValidMask); break;
        case SpanRole::Intensity: err = assign(range.intensity); break;
        case SpanRole::Confidence: err = assign(range.confidence); break;
        case SpanRole::RawRange: err = assign(range.rangeRaw); break;
        case SpanRole::RawIntensity: err = assign(range.intensityRaw); break;
        case SpanRole::RawConfidence: err = assign(range.confidenceRaw); break;
        case SpanRole::RGB: err = assign(range.rgb); break;
        default: return GraphicsFrameError::InvalidInput;
        }
        if (err != GraphicsFrameError::None) return err;
    }
    if (!range.isValid()) return GraphicsFrameError::InvalidInput;
    target.push_back({std::move(desc), std::move(range), std::move(initialView)});
    return GraphicsFrameError::None;
}

template<class Payload>
GraphicsFrameError decodeGeometryResource(WireReader& rr, bool isSurface, std::uint32_t spanCount,
                                          std::uint32_t scalarCount, GraphicsResourceDescriptor desc,
                                          std::optional<InitialView3D> initialView,
                                          const GraphicsWireSpanImporter& importer,
                                          std::vector<GraphicsResource<Payload>>& target) {
    if (spanCount < (isSurface ? 2U : 1U)) return GraphicsFrameError::InvalidInput;
    if (const auto countErr = rr.checkCount(scalarCount, 24U, kMaxSpans); countErr != WireError::None) {
        return toFrameError(countErr);
    }

    std::uint16_t coordinateUnitCode = 0, reserved = 0;
    WireError e = rr.u16(coordinateUnitCode);
    if (e == WireError::None) e = rr.u16(reserved);
    if (e != WireError::None) return toFrameError(e);
    if (reserved != 0U) return GraphicsFrameError::InvalidInput;

    Payload payload;
    if (!decodeLengthUnit(coordinateUnitCode, payload.coordinateUnit)) return GraphicsFrameError::InvalidInput;
    payload.scalarFields.resize(scalarCount);
    for (std::uint32_t i = 0; i < scalarCount; ++i) {
        if ((e = rr.string(payload.scalarFields[i].name)) != WireError::None) return toFrameError(e);
        if (const auto dErr = readDescriptor(rr, payload.scalarFields[i].descriptor); dErr != GraphicsFrameError::None) {
            return dErr;
        }
    }

    if (const auto spanErr = rr.checkCount(spanCount, 24U, kMaxSpans); spanErr != WireError::None) {
        return toFrameError(spanErr);
    }
    if (rr.remaining() != static_cast<std::size_t>(spanCount) * 24U) return GraphicsFrameError::InvalidInput;

    std::array<SpanRow, 16> inlineRows{};
    std::vector<SpanRow> overflowRows;
    if (spanCount > inlineRows.size()) overflowRows.reserve(spanCount - inlineRows.size());
    auto rowAt = [&](std::uint32_t index) -> SpanRow& {
        return index < inlineRows.size() ? inlineRows[index] : overflowRows[index - inlineRows.size()];
    };

    std::size_t pointCount = 0;
    bool seenXYZ = false;
    for (std::uint32_t i = 0; i < spanCount; ++i) {
        SpanRow row;
        if (const auto rowErr = readSpanRow(rr, row); rowErr != GraphicsFrameError::None) return rowErr;
        if (i < inlineRows.size()) inlineRows[i] = row; else overflowRows.push_back(row);
        if (row.role == static_cast<std::uint16_t>(SpanRole::XYZ)) {
            if (seenXYZ || row.roleIndex != 0U || row.elementCount == 0U || (row.elementCount % 3U) != 0U) {
                return GraphicsFrameError::InvalidInput;
            }
            if (row.elementCount > (std::numeric_limits<std::size_t>::max)() / sizeof(float)) {
                return GraphicsFrameError::InvalidInput;
            }
            seenXYZ = true;
            pointCount = static_cast<std::size_t>(row.elementCount / 3U);
        }
    }
    if (!seenXYZ) return GraphicsFrameError::InvalidInput;

    std::array<bool, 16> inlineFields{};
    std::vector<bool> overflowFields;
    if (scalarCount > inlineFields.size()) overflowFields.assign(scalarCount - inlineFields.size(), false);
    auto fieldSeenAt = [&](std::uint32_t index) -> bool {
        return index < inlineFields.size() ? inlineFields[index] : overflowFields[index - inlineFields.size()];
    };
    auto markFieldSeen = [&](std::uint32_t index) {
        if (index < inlineFields.size()) inlineFields[index] = true; else overflowFields[index - inlineFields.size()] = true;
    };

    bool seenTriangles = false, seenScalars = false, seenRGB = false;
    for (std::uint32_t i = 0; i < spanCount; ++i) {
        const auto& row = rowAt(i);
        std::uint64_t byteCount = 0;
        switch (static_cast<SpanRole>(row.role)) {
        case SpanRole::XYZ:
            if (!checkedSpanBytes(row.elementCount, sizeof(float), row.byteOffset, byteCount)) {
                return GraphicsFrameError::InvalidInput;
            }
            break;
        case SpanRole::Triangles:
            if (!isSurface || seenTriangles || row.roleIndex != 0U || row.elementCount == 0U
                || (row.elementCount % 3U) != 0U
                || !checkedSpanBytes(row.elementCount, sizeof(std::uint32_t), row.byteOffset, byteCount)) {
                return GraphicsFrameError::InvalidInput;
            }
            seenTriangles = true;
            break;
        case SpanRole::SurfaceScalars:
            if (!isSurface || seenScalars || row.roleIndex != 0U || row.elementCount != pointCount
                || !checkedSpanBytes(row.elementCount, sizeof(float), row.byteOffset, byteCount)) {
                return GraphicsFrameError::InvalidInput;
            }
            seenScalars = true;
            break;
        case SpanRole::RGB: {
            std::size_t rgbCount = 0;
            if (seenRGB || row.roleIndex != 0U || !checkedMulSize(pointCount, 3U, rgbCount)
                || row.elementCount != rgbCount
                || !checkedSpanBytes(row.elementCount, sizeof(std::uint8_t), row.byteOffset, byteCount)) {
                return GraphicsFrameError::InvalidInput;
            }
            seenRGB = true;
            break;
        }
        case SpanRole::Field:
            if (row.roleIndex >= scalarCount || fieldSeenAt(row.roleIndex) || row.elementCount != pointCount
                || !checkedSpanBytes(row.elementCount, sizeof(float), row.byteOffset, byteCount)) {
                return GraphicsFrameError::InvalidInput;
            }
            markFieldSeen(row.roleIndex);
            break;
        default:
            return GraphicsFrameError::InvalidInput;
        }
    }
    if (isSurface && !seenTriangles) return GraphicsFrameError::InvalidInput;
    for (std::uint32_t i = 0; i < scalarCount; ++i) {
        if (!fieldSeenAt(i)) return GraphicsFrameError::InvalidInput;
    }

    for (std::uint32_t i = 0; i < spanCount; ++i) {
        const auto& row = rowAt(i);
        const auto assign = [&](auto& dst) -> GraphicsFrameError {
            using SpanType = std::remove_reference_t<decltype(dst)>;
            using Elem = typename SpanType::value_type;
            auto span = importTypedSpan<Elem>(importer, row);
            if (!span) return span.error();
            dst = std::move(span).value();
            return GraphicsFrameError::None;
        };
        GraphicsFrameError err = GraphicsFrameError::None;
        switch (static_cast<SpanRole>(row.role)) {
        case SpanRole::XYZ: err = assign(payload.xyz); break;
        case SpanRole::RGB: err = assign(payload.rgb); break;
        case SpanRole::Field: err = assign(payload.scalarFields[row.roleIndex].values); break;
        case SpanRole::Triangles:
            if constexpr (std::is_same_v<Payload, SurfaceMeshData>) err = assign(payload.triangles);
            break;
        case SpanRole::SurfaceScalars:
            if constexpr (std::is_same_v<Payload, SurfaceMeshData>) err = assign(payload.scalars);
            break;
        default: return GraphicsFrameError::InvalidInput;
        }
        if (err != GraphicsFrameError::None) return err;
    }
    if constexpr (std::is_same_v<Payload, SurfaceMeshData>) {
        for (const std::uint32_t index : payload.triangles) {
            if (static_cast<std::size_t>(index) >= pointCount) return GraphicsFrameError::InvalidInput;
        }
    }
    if (!payload.isValid()) return GraphicsFrameError::InvalidInput;
    target.push_back({std::move(desc), std::move(payload), std::move(initialView)});
    return GraphicsFrameError::None;
}
GraphicsFrameError decodeGraphicsFrameBodyInto(GraphicsFrameWire::WireReader& r,
                                             const GraphicsWireSpanImporter& importer,
                                             GraphicsFrameContent& content,
                                             std::vector<GraphicsResourceDescriptor>* spareDescriptors)
{
    using namespace GraphicsFrameWire;
    std::uint32_t resourceCount = 0, frameFlags = 0, primaryComponentCode = 0;
    std::uint64_t frameIndex = 0;
    WireError e = r.u32(resourceCount);
    if (e == WireError::None) e = r.u32(frameFlags);
    if (e == WireError::None) e = r.u64(frameIndex);
    if (e == WireError::None) e = r.u32(primaryComponentCode);
    if (e != WireError::None) return toFrameError(e);
    if (frameFlags > 1U || (primaryComponentCode & ~0x0FU) != 0U) return GraphicsFrameError::InvalidInput;
    if (resourceCount == 0U) return GraphicsFrameError::InvalidInput;
    if (const auto countErr = r.checkCount(resourceCount, 40U, kMaxResources); countErr != WireError::None) {
        return toFrameError(countErr);
    }

    content.metadata.loadedFromFile = frameFlags != 0U;
    content.metadata.frameIndex = frameIndex;
    content.metadata.primaryFileComponent = static_cast<GraphicsFrameComponent>(primaryComponentCode);
    if ((e = r.string(content.metadata.sourceName)) != WireError::None) return toFrameError(e);
    if ((e = r.string(content.metadata.cohortId)) != WireError::None) return toFrameError(e);
    if ((e = r.string(content.metadata.frameId)) != WireError::None) return toFrameError(e);

    std::size_t totalSpans = 0;

    for (std::uint32_t i = 0; i < resourceCount; ++i) {
        std::uint16_t kindCode = 0, flags = 0;
        std::uint32_t resourceBytes = 0, spanCount = 0, scalarCount = 0, registrationCode = 0;
        e = r.u16(kindCode);
        if (e == WireError::None) e = r.u16(flags);
        if (e == WireError::None) e = r.u32(resourceBytes);
        if (e == WireError::None) e = r.u32(spanCount);
        if (e == WireError::None) e = r.u32(scalarCount);
        if (e == WireError::None) e = r.u32(registrationCode);
        if (e != WireError::None) return toFrameError(e);
        if (flags > 1U || resourceBytes < 20U) return GraphicsFrameError::InvalidInput;
        if (spanCount > kMaxSpans - totalSpans) return GraphicsFrameError::Capacity;
        totalSpans += spanCount;

        WireReader rr(nullptr, 0);
        if ((e = r.subreader(resourceBytes - 20U, rr)) != WireError::None) return toFrameError(e);
        if (const auto spanErr = rr.checkCount(spanCount, 24U, kMaxSpans); spanErr != WireError::None) {
            return toFrameError(spanErr);
        }

        if (kindCode < static_cast<std::uint16_t>(ResourceKind::Image)
            || kindCode > static_cast<std::uint16_t>(ResourceKind::Surface)) {
            return GraphicsFrameError::InvalidInput;
        }
        const auto kind = static_cast<ResourceKind>(kindCode);
        GraphicsResourceDescriptor desc;
        if (spareDescriptors != nullptr && !spareDescriptors->empty()) {
            desc = std::move(spareDescriptors->back());
            spareDescriptors->pop_back();
            desc.id.clear();
            desc.displayName.clear();
            desc.groupId.clear();
            desc.registeredResourceId.clear();
            desc.sourceGridResourceId.clear();
            desc.registration = GraphicsImageRegistration::Unspecified;
        }
        std::optional<InitialView3D> initialView;
        if (const auto commonErr = readCommonResource(rr, kind, flags != 0U, registrationCode, desc, initialView);
            commonErr != GraphicsFrameError::None) {
            if (spareDescriptors != nullptr) spareDescriptors->push_back(std::move(desc));
            return commonErr;
        }

        GraphicsFrameError err = GraphicsFrameError::None;
        switch (kind) {
        case ResourceKind::Image:
            err = decodeImageResource(rr, spanCount, scalarCount, std::move(desc), std::move(initialView), importer, content.images);
            break;
        case ResourceKind::Range:
            err = decodeRangeResource(rr, spanCount, scalarCount, std::move(desc), std::move(initialView), importer, content.ranges);
            break;
        case ResourceKind::PointCloud:
            err = decodeGeometryResource<PointCloudData>(rr, false, spanCount, scalarCount, std::move(desc),
                                                         std::move(initialView), importer, content.pointClouds);
            break;
        case ResourceKind::Surface:
            err = decodeGeometryResource<SurfaceMeshData>(rr, true, spanCount, scalarCount, std::move(desc),
                                                          std::move(initialView), importer, content.surfaces);
            break;
        }
        if (err != GraphicsFrameError::None) return err;
    }

    return GraphicsFrameError::None;
}
} // namespace

struct GraphicsFrameContentPool::Slot final
{
    GraphicsFrameContent content;
    std::vector<GraphicsResourceDescriptor> spareDescriptors;
    Slot* nextFree = nullptr;
    Slot* nextAll = nullptr;
};

struct GraphicsFrameContentPool::ControlBlockNode final
{
    ControlBlockNode* next = nullptr;
};

struct GraphicsFrameContentPool::FrameLease final
{
    std::shared_ptr<GraphicsFrameContentPool> pool;
    Slot* slot = nullptr;

    FrameLease(std::shared_ptr<GraphicsFrameContentPool> poolIn, Slot* slotIn) noexcept
        : pool(std::move(poolIn))
        , slot(slotIn)
    {
    }

    ~FrameLease() noexcept
    {
        if (pool && slot != nullptr)
        {
            pool->recycleSlot(slot);
        }
    }
};

template <typename T>
struct GraphicsFrameContentPool::ControlBlockAllocator
{
    using value_type = T;
    std::shared_ptr<GraphicsFrameContentPool> pool;

    explicit ControlBlockAllocator(std::shared_ptr<GraphicsFrameContentPool> poolIn) noexcept
        : pool(std::move(poolIn))
    {
    }

    template <typename U>
    ControlBlockAllocator(const ControlBlockAllocator<U>& other) noexcept
        : pool(other.pool)
    {
    }

    [[nodiscard]] T* allocate(const std::size_t n)
    {
        if (n == 1U && pool)
        {
            if (void* const mem = pool->allocateControlBlock(sizeof(T), alignof(T)))
            {
                return static_cast<T*>(mem);
            }
        }
        return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t(alignof(T))));
    }

    void deallocate(T* const p, const std::size_t n) noexcept
    {
        if (p == nullptr) return;
        if (n == 1U && pool && pool->deallocateControlBlock(p, sizeof(T), alignof(T)))
        {
            return;
        }
        ::operator delete(p, std::align_val_t(alignof(T)));
    }

    template <typename U>
    bool operator==(const ControlBlockAllocator<U>& other) const noexcept
    {
        return pool == other.pool;
    }

    template <typename U>
    bool operator!=(const ControlBlockAllocator<U>& other) const noexcept
    {
        return !(*this == other);
    }
};

struct GraphicsFrameContentPool::Impl final
{
    std::mutex mutex;
    Slot* allSlotsHead = nullptr;
    Slot* freeSlotsHead = nullptr;
    ControlBlockNode* freeControlHead = nullptr;
    std::size_t slotCount = 0;
    std::size_t controlBlockSize = 0;
    std::size_t controlBlockAlign = 0;

    ~Impl()
    {
        while (freeControlHead != nullptr)
        {
            ControlBlockNode* const node = freeControlHead;
            freeControlHead = node->next;
            ::operator delete(node, std::align_val_t(controlBlockAlign));
        }
        while (allSlotsHead != nullptr)
        {
            Slot* const slot = allSlotsHead;
            allSlotsHead = slot->nextAll;
            delete slot;
        }
    }
};

std::shared_ptr<GraphicsFrameContentPool> GraphicsFrameContentPool::create(const std::size_t initialCapacity)
{
    std::shared_ptr<GraphicsFrameContentPool> pool(new GraphicsFrameContentPool());
    pool->m_impl = std::make_unique<Impl>();
    if (initialCapacity > 0U)
    {
        pool->warmup(initialCapacity);
    }
    return pool;
}

GraphicsFrameContentPool::~GraphicsFrameContentPool() = default;

void GraphicsFrameContentPool::warmup(const std::size_t targetCount)
{
    if (!m_impl || targetCount == 0U) return;
    for (std::size_t i = m_impl->slotCount; i < targetCount; ++i)
    {
        auto* const slot = new Slot();
        slot->content.images.reserve(1U);
        slot->spareDescriptors.reserve(4U);
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        slot->nextAll = m_impl->allSlotsHead;
        m_impl->allSlotsHead = slot;
        slot->nextFree = m_impl->freeSlotsHead;
        m_impl->freeSlotsHead = slot;
        ++m_impl->slotCount;
    }

    const auto self = shared_from_this();
    std::vector<std::shared_ptr<FrameLease>> warmupLeases;
    warmupLeases.reserve(targetCount);
    for (std::size_t i = 0; i < targetCount; ++i)
    {
        warmupLeases.push_back(std::allocate_shared<FrameLease>(
            ControlBlockAllocator<FrameLease>(self), self, nullptr));
    }
    warmupLeases.clear();
}

GraphicsFrameContentPool::Slot* GraphicsFrameContentPool::acquireSlot()
{
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->freeSlotsHead != nullptr)
        {
            Slot* const slot = m_impl->freeSlotsHead;
            m_impl->freeSlotsHead = slot->nextFree;
            slot->nextFree = nullptr;
            return slot;
        }
    }
    auto* const slot = new Slot();
    slot->content.images.reserve(1U);
    slot->spareDescriptors.reserve(4U);
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    slot->nextAll = m_impl->allSlotsHead;
    m_impl->allSlotsHead = slot;
    ++m_impl->slotCount;
    return slot;
}

void GraphicsFrameContentPool::recycleSlot(Slot* const slot) noexcept
{
    if (slot == nullptr) return;
    GraphicsFrameContent& content = slot->content;
    auto recycleCollection = [&](auto& resources) {
        for (auto& res : resources)
        {
            res.payload = {};
            res.initialView.reset();
            slot->spareDescriptors.push_back(std::move(res.descriptor));
        }
        resources.clear();
    };
    recycleCollection(content.images);
    recycleCollection(content.ranges);
    recycleCollection(content.pointClouds);
    recycleCollection(content.surfaces);
    content.metadata.sourceName.clear();
    content.metadata.cohortId.clear();
    content.metadata.frameId.clear();
    content.metadata.frameIndex = 0U;
    content.metadata.loadedFromFile = false;
    content.metadata.primaryFileComponent = GraphicsFrameComponent::None;

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    slot->nextFree = m_impl->freeSlotsHead;
    m_impl->freeSlotsHead = slot;
}

void* GraphicsFrameContentPool::allocateControlBlock(const std::size_t bytes, const std::size_t align)
{
    if (bytes < sizeof(ControlBlockNode)) return nullptr;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->controlBlockSize == 0U)
        {
            m_impl->controlBlockSize = bytes;
            m_impl->controlBlockAlign = align;
        }
        if (bytes == m_impl->controlBlockSize && align == m_impl->controlBlockAlign
            && m_impl->freeControlHead != nullptr)
        {
            ControlBlockNode* const node = m_impl->freeControlHead;
            m_impl->freeControlHead = node->next;
            return node;
        }
    }
    return ::operator new(bytes, std::align_val_t(align));
}

bool GraphicsFrameContentPool::deallocateControlBlock(
    void* const p, const std::size_t bytes, const std::size_t align) noexcept
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (bytes == m_impl->controlBlockSize && align == m_impl->controlBlockAlign
        && bytes >= sizeof(ControlBlockNode))
    {
        auto* const node = static_cast<ControlBlockNode*>(p);
        node->next = m_impl->freeControlHead;
        m_impl->freeControlHead = node;
        return true;
    }
    return false;
}

GraphicsResult<GraphicsFrame> GraphicsFrameContentPool::publishSlot(Slot* const slot)
{
    const auto self = shared_from_this();
    auto lease = std::allocate_shared<FrameLease>(
        ControlBlockAllocator<FrameLease>(self), self, slot);
    const GraphicsFrameContent* const contentPtr = &slot->content;
    std::shared_ptr<const GraphicsFrameContent> aliased(std::move(lease), contentPtr);
    return GraphicsFrameBuilder::wrapPooledContent(std::move(aliased));
}

GraphicsResult<GraphicsFrame> decodeGraphicsFrameBody(GraphicsFrameWire::WireReader& r,
                                                      const GraphicsWireSpanImporter& importer,
                                                      GraphicsFrameContext& context,
                                                      GraphicsFrameContentPool* const pool)
{
    if (pool != nullptr && !context.isManaged())
    {
        GraphicsFrameContentPool::Slot* const slot = pool->acquireSlot();
        const GraphicsFrameError err = decodeGraphicsFrameBodyInto(
            r, importer, slot->content, &slot->spareDescriptors);
        if (err != GraphicsFrameError::None)
        {
            pool->recycleSlot(slot);
            return err;
        }
        auto frameRes = pool->publishSlot(slot);
        if (!frameRes)
        {
            pool->recycleSlot(slot);
            return frameRes.error();
        }
        return frameRes;
    }

    GraphicsFrameBuilder builder(context);
    const GraphicsFrameError err = decodeGraphicsFrameBodyInto(r, importer, builder.content(), nullptr);
    if (err != GraphicsFrameError::None) return err;
    return std::move(builder).publish();
}
