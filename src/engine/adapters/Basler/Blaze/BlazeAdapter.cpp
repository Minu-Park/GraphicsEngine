#include "BlazeAdapter.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

namespace {

struct Coord3DPoint
{
    float x;
    float y;
    float z;
};

[[nodiscard]] Pylon::CPylonDataComponent findComponentByType(
    const Pylon::CPylonDataContainer& container,
    const Pylon::EComponentType type)
{
    for (size_t i = 0; i < container.GetDataComponentCount(); ++i)
    {
        const auto component = container.GetDataComponent(i);
        if (component.IsValid() && component.GetComponentType() == type)
        {
            return component;
        }
    }

    return {};
}

[[nodiscard]] std::size_t bytesPerPixel(const Pylon::EPixelType pixelType) noexcept
{
    switch (pixelType)
    {
    case Pylon::PixelType_Mono8:
    case Pylon::PixelType_Confidence8:
        return 1U;
    case Pylon::PixelType_Mono16:
    case Pylon::PixelType_Confidence16:
        return 2U;
    default:
        return 0U;
    }
}

[[nodiscard]] bool componentStride(const Pylon::CPylonDataComponent& component,
                                   const std::size_t fallbackBytesPerPixel,
                                   std::size_t& stride)
{
    if (component.GetStride(stride))
    {
        return true;
    }

    if (fallbackBytesPerPixel == 0U)
    {
        return false;
    }

    stride = static_cast<std::size_t>(component.GetWidth()) * fallbackBytesPerPixel
           + component.GetPaddingX();
    return true;
}

[[nodiscard]] bool hasSameExtent(const Pylon::CPylonDataComponent& component,
                                 const std::size_t width,
                                 const std::size_t height)
{
    return component.IsValid()
        && static_cast<std::size_t>(component.GetWidth()) == width
        && static_cast<std::size_t>(component.GetHeight()) == height;
}

[[nodiscard]] float readScalar(const std::uint8_t* row,
                               const std::size_t x,
                               const Pylon::EPixelType pixelType) noexcept
{
    switch (pixelType)
    {
    case Pylon::PixelType_Mono8:
    case Pylon::PixelType_Confidence8:
        return static_cast<float>(row[x]);
    case Pylon::PixelType_Mono16:
    case Pylon::PixelType_Confidence16:
        return static_cast<float>(reinterpret_cast<const std::uint16_t*>(row)[x]);
    default:
        return std::numeric_limits<float>::quiet_NaN();
    }
}

[[nodiscard]] std::uint8_t scalarToRgb8(const float value, const Pylon::EPixelType pixelType) noexcept
{
    if (!std::isfinite(value))
    {
        return 0U;
    }

    switch (pixelType)
    {
    case Pylon::PixelType_Mono8:
    case Pylon::PixelType_Confidence8:
        return static_cast<std::uint8_t>(value);
    case Pylon::PixelType_Mono16:
    case Pylon::PixelType_Confidence16:
        return static_cast<std::uint8_t>(static_cast<std::uint16_t>(value) >> 8U);
    default:
        return 255U;
    }
}

void copyScalarComponent(const Pylon::CPylonDataComponent& component,
                         const std::size_t width,
                         const std::size_t height,
                         std::vector<float>& values)
{
    const auto pixelType = component.GetPixelType();
    const std::size_t pixelBytes = bytesPerPixel(pixelType);
    if (pixelBytes == 0U || !hasSameExtent(component, width, height))
    {
        return;
    }

    const auto* src = static_cast<const std::uint8_t*>(component.GetData());
    if (src == nullptr)
    {
        return;
    }

    std::size_t stride = 0;
    if (!componentStride(component, pixelBytes, stride))
    {
        return;
    }

    values.resize(width * height);
    for (std::size_t y = 0; y < height; ++y)
    {
        const auto* row = src + y * stride;
        for (std::size_t x = 0; x < width; ++x)
        {
            values[y * width + x] = readScalar(row, x, pixelType);
        }
    }
}

void copyPointColorsFromIntensity(const Pylon::CPylonDataComponent& component,
                                  const std::size_t width,
                                  const std::size_t height,
                                  PointCloudData& cloud)
{
    const auto pixelType = component.GetPixelType();
    const std::size_t pixelBytes = bytesPerPixel(pixelType);
    if (pixelBytes == 0U || !hasSameExtent(component, width, height))
    {
        return;
    }

    const auto* src = static_cast<const std::uint8_t*>(component.GetData());
    if (src == nullptr)
    {
        return;
    }

    std::size_t stride = 0;
    if (!componentStride(component, pixelBytes, stride))
    {
        return;
    }

    const std::size_t pixelCount = width * height;
    cloud.rgb.resize(pixelCount * 3U);
    for (std::size_t y = 0; y < height; ++y)
    {
        const auto* row = src + y * stride;
        for (std::size_t x = 0; x < width; ++x)
        {
            const std::size_t index = y * width + x;
            const std::uint8_t gray = scalarToRgb8(readScalar(row, x, pixelType), pixelType);
            cloud.rgb[index * 3U] = gray;
            cloud.rgb[index * 3U + 1U] = gray;
            cloud.rgb[index * 3U + 2U] = gray;
        }
    }
}

[[nodiscard]] bool isFinitePoint(const Coord3DPoint& point) noexcept
{
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

}

std::optional<GraphicsScenePayload> BlazeAdapter::toScenePayload(
    const Pylon::CPylonDataContainer& container,
    const std::size_t frameIndex)
{
    const auto range = findComponentByType(container, Pylon::ComponentType_Range);
    if (!range.IsValid() || range.GetPixelType() != Pylon::PixelType_Coord3D_ABC32f)
    {
        return std::nullopt;
    }

    const std::size_t width = static_cast<std::size_t>(range.GetWidth());
    const std::size_t height = static_cast<std::size_t>(range.GetHeight());
    if (width == 0U || height == 0U)
    {
        return std::nullopt;
    }

    const auto* src = static_cast<const std::uint8_t*>(range.GetData());
    if (src == nullptr)
    {
        return std::nullopt;
    }

    std::size_t stride = 0;
    if (!componentStride(range, sizeof(Coord3DPoint), stride))
    {
        return std::nullopt;
    }

    const std::size_t pixelCount = width * height;

    RangeFrame frame;
    frame.width = static_cast<int>(width);
    frame.height = static_cast<int>(height);
    frame.sensorType = "Basler blaze";
    frame.frameId = std::to_string(frameIndex);
    frame.zValues.resize(pixelCount);
    frame.xValues.resize(pixelCount);
    frame.yValues.resize(pixelCount);
    frame.validMask.resize(pixelCount);

    PointCloudData cloud;
    cloud.xyz.resize(pixelCount * 3U);
    cloud.validMask.resize(pixelCount);

    for (std::size_t y = 0; y < height; ++y)
    {
        const auto* row = reinterpret_cast<const Coord3DPoint*>(src + y * stride);
        for (std::size_t x = 0; x < width; ++x)
        {
            const std::size_t index = y * width + x;
            const Coord3DPoint& point = row[x];
            const bool valid = isFinitePoint(point);

            frame.xValues[index] = point.x;
            frame.yValues[index] = point.y;
            frame.zValues[index] = point.z;
            frame.validMask[index] = valid ? 1U : 0U;

            cloud.xyz[index * 3U] = point.x;
            cloud.xyz[index * 3U + 1U] = point.y;
            cloud.xyz[index * 3U + 2U] = point.z;
            cloud.validMask[index] = valid ? 1U : 0U;
        }
    }

    const auto intensity = findComponentByType(container, Pylon::ComponentType_Intensity);
    copyScalarComponent(intensity, width, height, frame.intensity);
    copyPointColorsFromIntensity(intensity, width, height, cloud);

    const auto confidence = findComponentByType(container, Pylon::ComponentType_Confidence);
    copyScalarComponent(confidence, width, height, frame.confidence);

    GraphicsScenePayload payload;
    if (frame.isValid())
    {
        payload.rangeFrame = std::move(frame);
    }
    if (cloud.isValid())
    {
        payload.pointCloud = std::move(cloud);
    }

    if (!payload.rangeFrame.has_value() && !payload.pointCloud.has_value())
    {
        return std::nullopt;
    }

    return payload;
}
