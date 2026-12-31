#pragma once

/**
 * @file GraphicsCaptureInfo.h
 * @brief When, by which camera, from where and under which conditions data was captured.
 */

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace graphics_frame_detail
{
/**
 * The default value of a type, which lives until the program ends.
 *
 * Use it instead of a `static const Value` in a header. Where std::string is constexpr (C++20) a compiler may put such an
 * object into read-only memory without any code that sets it, while a C++17 file sets it at run time. The linker keeps one
 * object and one function, and those may come from different files. A pointer to storage is set at run time in every mode.
 */
template <typename Value>
[[nodiscard]] const Value& defaultValue() noexcept
{
    alignas(Value) static unsigned char storage[sizeof(Value)];
    static const Value* const value = ::new (static_cast<void*>(storage)) Value();
    return *value;
}
} // namespace graphics_frame_detail

/** Epoch of a capture time. */
enum class GraphicsClock : std::uint8_t
{
    // Frame records store these values: only append.
    /** No capture time. Then there are no ticks either. */
    NoClock,
    /**
     * Starts at an arbitrary moment chosen by the device. Compare it only with times of the same device, as long as the
     * device did not restart its clock.
     */
    Device,
    /**
     * Since 1970-01-01 00:00:00 TAI, as in PTP (IEEE 1588). Times of several devices can be compared; how well their
     * clocks were synchronized is not known here. This also applies to Utc.
     */
    Tai,
    /** Since 1970-01-01 00:00:00 UTC, without leap seconds. */
    Utc
};

/**
 * Time stamp of the capture as the device reported it.
 *
 * Devices mean different moments by it, for example the start of the exposure, of the readout or of the transfer. This
 * structure does not tell which one it is.
 */
struct GraphicsCaptureTime
{
    std::uint64_t ticks = 0;
    /** Zero when the device does not report its tick rate; the ticks then only give an order. */
    std::uint64_t ticksPerSecond = 0;
    GraphicsClock clock = GraphicsClock::NoClock;

    /** Whether the ticks belong to a clock. Without one nobody can tell what they count. */
    [[nodiscard]] bool isValid() const noexcept { return clock != GraphicsClock::NoClock || ticks == 0U; }

    /** @brief Returns the time since the epoch, or nothing without a time, a known rate or enough range. */
    [[nodiscard]] std::optional<std::uint64_t> nanoseconds() const noexcept
    {
        constexpr std::uint64_t perSecond = 1'000'000'000U;
        if (clock == GraphicsClock::NoClock || ticksPerSecond == 0U) return std::nullopt;
        const std::uint64_t seconds = ticks / ticksPerSecond;
        if (seconds >= (std::numeric_limits<std::uint64_t>::max)() / perSecond) return std::nullopt;
        // The fraction is below one second, so a double holds it to far less than a nanosecond.
        const double fraction = static_cast<double>(ticks % ticksPerSecond) / static_cast<double>(ticksPerSecond);
        return seconds * perSecond + static_cast<std::uint64_t>(fraction * static_cast<double>(perSecond) + 0.5);
    }
};

/** What the samples describe. Standard measurement roles follow GenICam SFNC. */
enum class GraphicsContentKind : std::uint8_t
{
    // Frame records store these values: only append.
    Unspecified,
    Intensity,
    Infrared,
    Ultraviolet,
    Range,
    Reflectance,
    Confidence,
    Scatter,
    Disparity,
    Multispectral,
    /** Independently reported disparity-error diagnostic; its stored code alone implies no physical unit or validity. */
    DisparityError
};

/** First column and row of this data in the full sensor image, in pixels of this data. */
struct GraphicsRegionOffset
{
    std::uint32_t x = 0;
    std::uint32_t y = 0;
};

/**
 * Rigid transform into a reference coordinate system: reference = rotation * point + translation.
 *
 * The translation has the length unit of the resource. For an image it is the pose of the
 * camera in millimeters, with X right, Y down and Z forward.
 */
struct GraphicsPose
{
    /** Unit quaternion in the order w, x, y, z. */
    std::array<double, 4> rotation{1.0, 0.0, 0.0, 0.0};
    std::array<double, 3> translation{};

    [[nodiscard]] bool isValid() const noexcept
    {
        double squared = 0.0;
        for (const double value : rotation) squared += value * value;
        for (const double value : translation)
            if (!std::isfinite(value)) return false;
        // Written so that a NaN component fails. The tolerance admits single-precision sources.
        return std::abs(squared - 1.0) <= 1e-5;
    }
};

enum class GraphicsDistortionModel : std::uint8_t
{
    // Frame records store these values: only append.
    /** The producer did not report whether and how the lens distorts. */
    Unspecified,
    /** The image has no distortion, so all coefficients are zero. */
    NoDistortion,
    /** Radial and tangential, with the coefficients k1, k2, p1, p2, k3, k4, k5, k6. */
    BrownConrady
};

/**
 * Pinhole camera model. Pixel values count from the first pixel of this resource, and 0 is the center of that pixel, not
 * its edge. A device that counts from the edge therefore reports a principal point that is 0.5 larger.
 */
struct GraphicsCameraCalibration
{
    /** Horizontal and vertical focal length in pixels. */
    std::array<double, 2> focalLength{};
    std::array<double, 2> principalPoint{};
    GraphicsDistortionModel distortionModel = GraphicsDistortionModel::Unspecified;
    std::array<double, 8> distortion{};
    /** Distance between the cameras of a stereo pair in millimeters. Zero is a single camera; nothing is not reported. */
    std::optional<double> stereoBaseline;

    [[nodiscard]] bool isValid() const noexcept
    {
        for (const double value : focalLength)
            if (!std::isfinite(value) || value <= 0.0) return false;
        for (const double value : principalPoint)
            if (!std::isfinite(value)) return false;
        for (const double value : distortion)
            if (!std::isfinite(value) || (distortionModel == GraphicsDistortionModel::NoDistortion && value != 0.0))
                return false;
        return !stereoBaseline || (std::isfinite(*stereoBaseline) && *stereoBaseline >= 0.0);
    }
};

struct GraphicsCamera
{
    std::string vendor;
    std::string model;
    std::string serialNumber;
    std::optional<GraphicsCameraCalibration> calibration;
};

enum class GraphicsAttributeType : std::uint8_t
{
    // Frame records store these values: only append.
    Real,
    Integer,
    Boolean,
    Text
};

/** One named value. Only the member that belongs to the type is set. */
struct GraphicsAttribute
{
    std::string name;
    /** Empty for a value without a unit. */
    std::string unit;
    GraphicsAttributeType type = GraphicsAttributeType::Real;
    /** Integer, and Boolean as zero or one. */
    std::int64_t integer = 0;
    double real = 0.0;
    std::string text;
};

/**
 * Common attribute names. Names and units are those of the GenICam SFNC, so that consumers
 * find the same value whatever device it came from. Producers may add names of their own.
 */
namespace GraphicsAttributeName
{
inline constexpr std::string_view ExposureTime = "ExposureTime"; // us
inline constexpr std::string_view Gain = "Gain";
inline constexpr std::string_view BlackLevel = "BlackLevel";
inline constexpr std::string_view Gamma = "Gamma";
inline constexpr std::string_view BinningHorizontal = "BinningHorizontal";
inline constexpr std::string_view BinningVertical = "BinningVertical";
inline constexpr std::string_view DecimationHorizontal = "DecimationHorizontal";
inline constexpr std::string_view DecimationVertical = "DecimationVertical";
inline constexpr std::string_view ReverseX = "ReverseX";
inline constexpr std::string_view ReverseY = "ReverseY";
inline constexpr std::string_view AcquisitionFrameRate = "AcquisitionFrameRate"; // Hz
inline constexpr std::string_view AcquisitionLineRate = "AcquisitionLineRate"; // Hz
inline constexpr std::string_view EncoderValue = "EncoderValue";
inline constexpr std::string_view CounterValue = "CounterValue";
inline constexpr std::string_view TimerValue = "TimerValue"; // us
inline constexpr std::string_view LineStatusAll = "LineStatusAll";
inline constexpr std::string_view LightBrightness = "LightBrightness"; // %
inline constexpr std::string_view DeviceTemperature = "DeviceTemperature"; // C
} // namespace GraphicsAttributeName

/**
 * Named values in the order in which they were first set.
 *
 * Only the first size() elements belong to the list. As in GraphicsResourceList, elements past
 * size() stay constructed so that the next frame reuses their string capacity.
 */
class GraphicsAttributeList final
{
public:
    using value_type = GraphicsAttribute;
    using const_iterator = const GraphicsAttribute*;
    using iterator = const_iterator;

    /** Bounds the work that an untrusted file or peer can cause. */
    static constexpr std::size_t kMaximumCount = 256U;

    GraphicsAttributeList() = default;
    GraphicsAttributeList(const GraphicsAttributeList& other) { assign(other); }
    GraphicsAttributeList(GraphicsAttributeList&& other) noexcept
        : m_storage(std::move(other.m_storage))
        , m_size(std::exchange(other.m_size, 0U))
    {
        other.m_storage.clear();
    }
    GraphicsAttributeList& operator=(const GraphicsAttributeList& other)
    {
        if (this != &other) assign(other);
        return *this;
    }
    GraphicsAttributeList& operator=(GraphicsAttributeList&& other) noexcept
    {
        if (this != &other)
        {
            m_storage = std::move(other.m_storage);
            m_size = std::exchange(other.m_size, 0U);
            other.m_storage.clear();
        }
        return *this;
    }

    [[nodiscard]] std::size_t size() const noexcept { return m_size; }
    [[nodiscard]] bool empty() const noexcept { return m_size == 0U; }
    [[nodiscard]] const GraphicsAttribute* begin() const noexcept { return m_storage.data(); }
    [[nodiscard]] const GraphicsAttribute* end() const noexcept { return m_storage.data() + m_size; }
    [[nodiscard]] const GraphicsAttribute& operator[](const std::size_t index) const noexcept
    {
        return m_storage[index];
    }

    /** @brief Returns the attribute with this exact name, or null. */
    [[nodiscard]] const GraphicsAttribute* find(const std::string_view name) const noexcept
    {
        for (const GraphicsAttribute& attribute : *this)
            if (attribute.name == name) return &attribute;
        return nullptr;
    }

    // Each setter replaces the attribute of the same name or appends a new one.
    void setReal(const std::string_view name, const double value, const std::string_view unit = {})
    {
        set(name, unit, GraphicsAttributeType::Real, 0, value, {});
    }
    void setInteger(const std::string_view name, const std::int64_t value, const std::string_view unit = {})
    {
        set(name, unit, GraphicsAttributeType::Integer, value, 0.0, {});
    }
    void setBoolean(const std::string_view name, const bool value)
    {
        set(name, {}, GraphicsAttributeType::Boolean, value ? 1 : 0, 0.0, {});
    }
    void setText(const std::string_view name, const std::string_view value)
    {
        set(name, {}, GraphicsAttributeType::Text, 0, 0.0, value);
    }

    /** Appends an element in its default state for a decoder to fill; isValid() checks the result. */
    [[nodiscard]] GraphicsAttribute& appendRecycled()
    {
        if (m_size == m_storage.size()) m_storage.emplace_back();
        return m_storage[m_size++];
    }

    /** Resets every used element and keeps it for reuse. */
    void clear() noexcept
    {
        for (std::size_t index = 0; index < m_size; ++index) resetElement(m_storage[index]);
        m_size = 0U;
    }

    /** @brief Reports whether the count is within its limit, every name is set and unique, and a Boolean is zero or one. */
    [[nodiscard]] bool isValid() const noexcept
    {
        if (m_size > kMaximumCount) return false;
        for (const GraphicsAttribute& attribute : *this)
        {
            if (attribute.name.empty() || find(attribute.name) != &attribute) return false;
            if (attribute.type == GraphicsAttributeType::Boolean && attribute.integer != 0 && attribute.integer != 1) return false;
        }
        return true;
    }

private:
    void set(const std::string_view name, const std::string_view unit, const GraphicsAttributeType type,
             const std::int64_t integer, const double real, const std::string_view text)
    {
        const auto fill = [&](GraphicsAttribute& target) {
            target.unit.assign(unit.data(), unit.size());
            target.type = type;
            target.integer = integer;
            target.real = real;
            target.text.assign(text.data(), text.size());
        };
        if (const GraphicsAttribute* const existing = find(name))
        {
            fill(m_storage[static_cast<std::size_t>(existing - m_storage.data())]);
            return;
        }
        if (m_size == m_storage.size())
        {
            // Filled before the storage grows, because the arguments may refer to an element.
            GraphicsAttribute fresh;
            fresh.name.assign(name.data(), name.size());
            fill(fresh);
            m_storage.push_back(std::move(fresh));
        }
        else
        {
            m_storage[m_size].name.assign(name.data(), name.size());
            fill(m_storage[m_size]);
        }
        ++m_size;
    }

    void assign(const GraphicsAttributeList& other)
    {
        if (m_storage.size() < other.m_size) m_storage.resize(other.m_size);
        for (std::size_t index = 0; index < other.m_size; ++index) m_storage[index] = other.m_storage[index];
        for (std::size_t index = other.m_size; index < m_size; ++index) resetElement(m_storage[index]);
        m_size = other.m_size;
    }

    /** Copy-assigns the default value, which clears the strings and keeps their capacity. */
    static void resetElement(GraphicsAttribute& element) noexcept
    {
        element = graphics_frame_detail::defaultValue<GraphicsAttribute>();
    }

    std::vector<GraphicsAttribute> m_storage;
    std::size_t m_size = 0;
};

/**
 * Capture information of one resource. Every part is optional, and a producer sets only what
 * the device reported for this capture or what cannot have changed since it was read. Where zero is a possible answer, a
 * value that was not reported is absent, not zero.
 */
struct GraphicsCaptureInfo
{
    GraphicsCaptureTime time;
    GraphicsContentKind content = GraphicsContentKind::Unspecified;
    /** Nothing if the position on the sensor is not known. */
    std::optional<GraphicsRegionOffset> region;
    std::optional<GraphicsPose> pose;
    /** Reference system of the pose. Poses with the same nonempty id share one system. */
    std::string poseReferenceId;
    GraphicsCamera camera;
    /** Capture conditions such as GraphicsAttributeName::ExposureTime. */
    GraphicsAttributeList attributes;

    /** @brief Checks the numbers and names; an enumerator from a later version is accepted. */
    [[nodiscard]] bool isValid() const noexcept
    {
        return time.isValid() && (!pose || pose->isValid())
            && (!camera.calibration || camera.calibration->isValid())
            && attributes.isValid();
    }
};
