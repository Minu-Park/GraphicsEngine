#include "frameplane/GraphicsFrameWire.h"

#include <array>
#include <cstring>
#include <limits>

namespace GraphicsFrameWire {
void WireWriter::u8(std::uint8_t value) { output_.push_back(value); }
void WireWriter::u16(std::uint16_t value) { for (unsigned i = 0; i < 2; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i))); }
void WireWriter::u32(std::uint32_t value) { for (unsigned i = 0; i < 4; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i))); }
void WireWriter::u64(std::uint64_t value) { for (unsigned i = 0; i < 8; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i))); }
void WireWriter::i32(std::int32_t value) { u32(static_cast<std::uint32_t>(value)); }
void WireWriter::f64(double value) { static_assert(sizeof(value) == sizeof(std::uint64_t)); std::uint64_t bits; std::memcpy(&bits, &value, sizeof(bits)); u64(bits); }
void WireWriter::bytes(const void* data, std::size_t size) { if (size) { const auto* p = static_cast<const std::uint8_t*>(data); output_.insert(output_.end(), p, p + size); } }
WireError WireWriter::string(std::string_view value) { if (value.size() > kMaxStringBytes) return WireError::LimitExceeded; u32(static_cast<std::uint32_t>(value.size())); bytes(value.data(), value.size()); return WireError::None; }
WireError WireReader::integer(std::uint64_t& value, std::size_t width) noexcept { if (width > remaining()) return WireError::Truncated; std::uint64_t v = 0; for (std::size_t i = 0; i < width; ++i) v |= std::uint64_t(data_[position_ + i]) << (8 * i); position_ += width; value = v; return WireError::None; }
WireError WireReader::u8(std::uint8_t& value) noexcept { std::uint64_t v; auto e = integer(v, 1); if (e == WireError::None) value = static_cast<std::uint8_t>(v); return e; }
WireError WireReader::u16(std::uint16_t& value) noexcept { std::uint64_t v; auto e = integer(v, 2); if (e == WireError::None) value = static_cast<std::uint16_t>(v); return e; }
WireError WireReader::u32(std::uint32_t& value) noexcept { std::uint64_t v; auto e = integer(v, 4); if (e == WireError::None) value = static_cast<std::uint32_t>(v); return e; }
WireError WireReader::u64(std::uint64_t& value) noexcept { return integer(value, 8); }
WireError WireReader::i32(std::int32_t& value) noexcept { std::uint32_t v; auto e = u32(v); if (e == WireError::None) { static_assert(sizeof(v) == sizeof(value)); std::memcpy(&value, &v, sizeof(value)); } return e; }
WireError WireReader::f64(double& value) noexcept { std::uint64_t v; auto e = u64(v); if (e == WireError::None) std::memcpy(&value, &v, sizeof(value)); return e; }
WireError WireReader::bytes(void* output, std::size_t size) noexcept { if (size > remaining()) return WireError::Truncated; if (size && !output) return WireError::InvalidArgument; if (size) std::memcpy(output, data_ + position_, size); position_ += size; return WireError::None; }
WireError WireReader::string(std::string& value) { auto saved = position_; std::uint32_t size; auto e = u32(size); if (e != WireError::None) return e; if (size > kMaxStringBytes) { position_ = saved; return WireError::LimitExceeded; } if (size > remaining()) { position_ = saved; return WireError::Truncated; } if (size) value.assign(reinterpret_cast<const char*>(data_ + position_), size); else value.clear(); position_ += size; return WireError::None; }
WireError WireReader::checkCount(std::size_t count, std::size_t minElementBytes, std::size_t limit) const noexcept { if (!minElementBytes) return WireError::InvalidArgument; if (count > limit) return WireError::LimitExceeded; return count > remaining() / minElementBytes ? WireError::Truncated : WireError::None; }
}

namespace {
std::uint32_t wireImageFormat(GraphicsImagePixelFormat format) noexcept {
    switch (format) {
    case GraphicsImagePixelFormat::Unknown: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Unknown);
    case GraphicsImagePixelFormat::Mono8: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Mono8);
    case GraphicsImagePixelFormat::Mono10Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Mono10Packed);
    case GraphicsImagePixelFormat::Mono12Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Mono12Packed);
    case GraphicsImagePixelFormat::Mono14Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Mono14Packed);
    case GraphicsImagePixelFormat::Mono16: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Mono16);
    case GraphicsImagePixelFormat::Mono32: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Mono32);
    case GraphicsImagePixelFormat::Binary: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Binary);
    case GraphicsImagePixelFormat::RGB24: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGB24);
    case GraphicsImagePixelFormat::BGR24: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BGR24);
    case GraphicsImagePixelFormat::YCbCr422_8: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::YCbCr422_8);
    case GraphicsImagePixelFormat::YCbCr422_8_CbYCrY: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::YCbCr422_8_CbYCrY);
    case GraphicsImagePixelFormat::RGBA32: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGBA32);
    case GraphicsImagePixelFormat::RGB30: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGB30);
    case GraphicsImagePixelFormat::RGB48: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGB48);
    case GraphicsImagePixelFormat::BGR48: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BGR48);
    case GraphicsImagePixelFormat::RGB10Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGB10Packed);
    case GraphicsImagePixelFormat::RGB12Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGB12Packed);
    case GraphicsImagePixelFormat::RGB14Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGB14Packed);
    case GraphicsImagePixelFormat::BGR10Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BGR10Packed);
    case GraphicsImagePixelFormat::BGR12Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BGR12Packed);
    case GraphicsImagePixelFormat::BGR14Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BGR14Packed);
    case GraphicsImagePixelFormat::RGBA10Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGBA10Packed);
    case GraphicsImagePixelFormat::RGBA12Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGBA12Packed);
    case GraphicsImagePixelFormat::RGBA14Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGBA14Packed);
    case GraphicsImagePixelFormat::RGBA64: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGBA64);
    case GraphicsImagePixelFormat::BGRA32: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BGRA32);
    case GraphicsImagePixelFormat::BGRA10Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BGRA10Packed);
    case GraphicsImagePixelFormat::BGRA12Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BGRA12Packed);
    case GraphicsImagePixelFormat::BGRA14Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BGRA14Packed);
    case GraphicsImagePixelFormat::BGRA64: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BGRA64);
    case GraphicsImagePixelFormat::RGBX32: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGBX32);
    case GraphicsImagePixelFormat::RGBX10Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGBX10Packed);
    case GraphicsImagePixelFormat::RGBX12Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGBX12Packed);
    case GraphicsImagePixelFormat::RGBX14Packed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGBX14Packed);
    case GraphicsImagePixelFormat::RGBX64: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::RGBX64);
    case GraphicsImagePixelFormat::BayerGR8: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerGR8);
    case GraphicsImagePixelFormat::BayerGR10: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerGR10);
    case GraphicsImagePixelFormat::BayerGR12: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerGR12);
    case GraphicsImagePixelFormat::BayerGR14: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerGR14);
    case GraphicsImagePixelFormat::BayerGR16: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerGR16);
    case GraphicsImagePixelFormat::BayerRG8: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerRG8);
    case GraphicsImagePixelFormat::BayerRG10: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerRG10);
    case GraphicsImagePixelFormat::BayerRG12: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerRG12);
    case GraphicsImagePixelFormat::BayerRG14: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerRG14);
    case GraphicsImagePixelFormat::BayerRG16: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerRG16);
    case GraphicsImagePixelFormat::BayerGB8: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerGB8);
    case GraphicsImagePixelFormat::BayerGB10: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerGB10);
    case GraphicsImagePixelFormat::BayerGB12: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerGB12);
    case GraphicsImagePixelFormat::BayerGB14: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerGB14);
    case GraphicsImagePixelFormat::BayerGB16: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerGB16);
    case GraphicsImagePixelFormat::BayerBG8: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerBG8);
    case GraphicsImagePixelFormat::BayerBG10: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerBG10);
    case GraphicsImagePixelFormat::BayerBG12: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerBG12);
    case GraphicsImagePixelFormat::BayerBG14: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerBG14);
    case GraphicsImagePixelFormat::BayerBG16: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BayerBG16);
    case GraphicsImagePixelFormat::BiColorRGBG8: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorRGBG8);
    case GraphicsImagePixelFormat::BiColorRGBG10: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorRGBG10);
    case GraphicsImagePixelFormat::BiColorRGBG12: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorRGBG12);
    case GraphicsImagePixelFormat::BiColorGRGB8: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorGRGB8);
    case GraphicsImagePixelFormat::BiColorGRGB10: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorGRGB10);
    case GraphicsImagePixelFormat::BiColorGRGB12: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorGRGB12);
    case GraphicsImagePixelFormat::BiColorBGRG8: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorBGRG8);
    case GraphicsImagePixelFormat::BiColorBGRG10: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorBGRG10);
    case GraphicsImagePixelFormat::BiColorBGRG12: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorBGRG12);
    case GraphicsImagePixelFormat::BiColorGBGR8: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorGBGR8);
    case GraphicsImagePixelFormat::BiColorGBGR10: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorGBGR10);
    case GraphicsImagePixelFormat::BiColorGBGR12: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::BiColorGBGR12);
    case GraphicsImagePixelFormat::Raw: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Raw);
    case GraphicsImagePixelFormat::Jpeg: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Jpeg);
    case GraphicsImagePixelFormat::Mono32Signed: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Mono32Signed);
    case GraphicsImagePixelFormat::Mono32Float: return static_cast<std::uint32_t>(GraphicsFrameWire::ImageFormat::Mono32Float);
    }
    return 0;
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
    std::array<GraphicsWireStorageRef, 16> inlineRefs{};
    std::vector<GraphicsWireStorageRef> overflowRefs;
    if (frame.images().size() > inlineRefs.size()) overflowRefs.reserve(frame.images().size() - inlineRefs.size());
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
