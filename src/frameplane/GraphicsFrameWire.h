#pragma once

#include "engine/GraphicsFrame.h"
#include "engine/GraphicsFrameContext.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace GraphicsFrameWire {
inline constexpr std::size_t kMaxFrames = 256;
inline constexpr std::size_t kMaxResources = 4096;
inline constexpr std::size_t kMaxStorageRefs = 4096;
inline constexpr std::size_t kMaxSpans = 65535;
inline constexpr std::size_t kMaxStringBytes = 65536;

enum class ResourceKind : std::uint16_t { Image = 1, Range = 2, PointCloud = 3, Surface = 4 };
enum class SpanRole : std::uint16_t { Pixels = 1, Z = 2, X = 3, Y = 4, RangeValidity = 5, IntensityValidity = 6, ConfidenceValidity = 7, Intensity = 8, Confidence = 9, RawRange = 10, RawIntensity = 11, RawConfidence = 12, RGB = 13, XYZ = 14, Triangles = 15, SurfaceScalars = 16, Field = 17 };
enum class ImageFormat : std::uint32_t {
    Unknown = 1,
    Mono8 = 2,
    Mono10Packed = 3,
    Mono12Packed = 4,
    Mono14Packed = 5,
    Mono16 = 6,
    Mono32 = 7,
    Binary = 8,
    RGB24 = 9,
    BGR24 = 10,
    YCbCr422_8 = 11,
    YCbCr422_8_CbYCrY = 12,
    RGBA32 = 13,
    RGB30 = 14,
    RGB48 = 15,
    BGR48 = 16,
    RGB10Packed = 17,
    RGB12Packed = 18,
    RGB14Packed = 19,
    BGR10Packed = 20,
    BGR12Packed = 21,
    BGR14Packed = 22,
    RGBA10Packed = 23,
    RGBA12Packed = 24,
    RGBA14Packed = 25,
    RGBA64 = 26,
    BGRA32 = 27,
    BGRA10Packed = 28,
    BGRA12Packed = 29,
    BGRA14Packed = 30,
    BGRA64 = 31,
    RGBX32 = 32,
    RGBX10Packed = 33,
    RGBX12Packed = 34,
    RGBX14Packed = 35,
    RGBX64 = 36,
    BayerGR8 = 37,
    BayerGR10 = 38,
    BayerGR12 = 39,
    BayerGR14 = 40,
    BayerGR16 = 41,
    BayerRG8 = 42,
    BayerRG10 = 43,
    BayerRG12 = 44,
    BayerRG14 = 45,
    BayerRG16 = 46,
    BayerGB8 = 47,
    BayerGB10 = 48,
    BayerGB12 = 49,
    BayerGB14 = 50,
    BayerGB16 = 51,
    BayerBG8 = 52,
    BayerBG10 = 53,
    BayerBG12 = 54,
    BayerBG14 = 55,
    BayerBG16 = 56,
    BiColorRGBG8 = 57,
    BiColorRGBG10 = 58,
    BiColorRGBG12 = 59,
    BiColorGRGB8 = 60,
    BiColorGRGB10 = 61,
    BiColorGRGB12 = 62,
    BiColorBGRG8 = 63,
    BiColorBGRG10 = 64,
    BiColorBGRG12 = 65,
    BiColorGBGR8 = 66,
    BiColorGBGR10 = 67,
    BiColorGBGR12 = 68,
    Raw = 69,
    Jpeg = 70,
    Mono32Signed = 71,
    Mono32Float = 72,
};
enum class LengthUnit : std::uint16_t { Millimeter = 1, Micrometer = 2, Nanometer = 3, Unspecified = 4 };
enum class XYMode : std::uint16_t { PixelGrid = 1, UniformPhysical = 2, ExplicitXY = 3 };
enum class MeasurementDomain : std::uint16_t { Native = 1, Decoded = 2, Calibrated = 3, Derived = 4, Displayed = 5 };
enum class SampleKind : std::uint16_t { Pixel = 1, GridSample = 2, Point = 3, Scalar = 4 };
enum class WireError { None, Truncated, LimitExceeded, InvalidArgument };

class WireWriter {
public:
    explicit WireWriter(std::vector<std::uint8_t>& output) : output_(output) {}
    std::size_t size() const noexcept { return output_.size(); }
    void reserve(std::size_t size) { output_.reserve(size); }
    void u8(std::uint8_t value);
    void u16(std::uint16_t value);
    void u32(std::uint32_t value);
    void u64(std::uint64_t value);
    void i32(std::int32_t value);
    void f64(double value);
    void bytes(const void* data, std::size_t size);
    WireError string(std::string_view value);
private:
    std::vector<std::uint8_t>& output_;
};

class WireReader {
public:
    WireReader(const void* data, std::size_t size) : data_(static_cast<const std::uint8_t*>(data)), size_(size) {}
    std::size_t remaining() const noexcept { return size_ - position_; }
    WireError u8(std::uint8_t& value) noexcept;
    WireError u16(std::uint16_t& value) noexcept;
    WireError u32(std::uint32_t& value) noexcept;
    WireError u64(std::uint64_t& value) noexcept;
    WireError i32(std::int32_t& value) noexcept;
    WireError f64(double& value) noexcept;
    WireError bytes(void* output, std::size_t size) noexcept;
    WireError string(std::string& value);
    WireError subreader(std::size_t size, WireReader& out) noexcept;
    WireError checkCount(std::size_t count, std::size_t minElementBytes, std::size_t limit) const noexcept;
private:
    WireError integer(std::uint64_t& value, std::size_t width) noexcept;
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t position_ = 0;
};
}

struct GraphicsWireStorageRef { std::uint32_t storageIndex; std::uint64_t byteOffset; };
class GraphicsWireStorageResolver {
public:
    virtual ~GraphicsWireStorageResolver() = default;
    virtual GraphicsResult<GraphicsWireStorageRef> resolve(const void* data, std::size_t bytes, std::size_t alignment) const noexcept = 0;
};
class GraphicsWireSpanImporter {
public:
    virtual ~GraphicsWireSpanImporter() = default;
    virtual GraphicsResult<GraphicsSpan<std::uint8_t>> import(std::uint32_t storageIndex, std::uint64_t byteOffset, std::uint64_t bytes, std::size_t alignment) const noexcept = 0;
};
/**
 * Ref-counted pool of GraphicsFrameContent slots and std::allocate_shared control blocks
 * so decoded reader-view frames allocate zero heap blocks in steady state while safely
 * outliving the session that created them.
 */
class GraphicsFrameContentPool final : public std::enable_shared_from_this<GraphicsFrameContentPool>
{
public:
    struct Slot;
    struct ControlBlockNode;

    [[nodiscard]] static std::shared_ptr<GraphicsFrameContentPool> create(std::size_t initialCapacity = 0U);
    ~GraphicsFrameContentPool();
    GraphicsFrameContentPool(const GraphicsFrameContentPool&) = delete;
    GraphicsFrameContentPool& operator=(const GraphicsFrameContentPool&) = delete;

    void warmup(std::size_t targetCount);

private:
    friend GraphicsResult<GraphicsFrame> decodeGraphicsFrameBody(
        GraphicsFrameWire::WireReader&,
        const GraphicsWireSpanImporter&,
        GraphicsFrameContext&,
        GraphicsFrameContentPool*);

    GraphicsFrameContentPool() = default;

    struct FrameLease;
    template <typename T>
    struct ControlBlockAllocator;

    [[nodiscard]] Slot* acquireSlot();
    void recycleSlot(Slot* slot) noexcept;
    [[nodiscard]] void* allocateControlBlock(std::size_t bytes, std::size_t align);
    [[nodiscard]] bool deallocateControlBlock(void* p, std::size_t bytes, std::size_t align) noexcept;
    [[nodiscard]] GraphicsResult<GraphicsFrame> publishSlot(Slot* slot);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

[[nodiscard]] GraphicsResult<std::size_t> encodeGraphicsFrameBody(const GraphicsFrame&, const GraphicsWireStorageResolver&, GraphicsFrameWire::WireWriter&);
[[nodiscard]] GraphicsResult<GraphicsFrame> decodeGraphicsFrameBody(
    GraphicsFrameWire::WireReader&,
    const GraphicsWireSpanImporter&,
    GraphicsFrameContext&,
    GraphicsFrameContentPool* pool = nullptr);
