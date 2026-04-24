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

[[nodiscard]] std::size_t orientedIndex(const std::size_t x,
                                        const std::size_t y,
                                        const std::size_t width,
                                        const std::size_t height,
                                        const BlazeAdapter::Options& options) noexcept
{
    const std::size_t dstX = options.flipHorizontal ? (width - 1U - x) : x;
    const std::size_t dstY = options.flipVertical ? (height - 1U - y) : y;
    return dstY * width + dstX;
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
                         std::vector<float>& values,
                         const BlazeAdapter::Options& options)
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
            values[orientedIndex(x, y, width, height, options)] = readScalar(row, x, pixelType);
        }
    }
}

struct ScalarComponentView
{
    const std::uint8_t* data = nullptr;
    std::size_t stride = 0;
    Pylon::EPixelType pixelType = Pylon::PixelType_Mono8;
    bool valid = false;
};

[[nodiscard]] ScalarComponentView scalarComponentView(const Pylon::CPylonDataComponent& component,
                                                      const std::size_t width,
                                                      const std::size_t height)
{
    ScalarComponentView view;
    const auto pixelType = component.GetPixelType();
    const std::size_t pixelBytes = bytesPerPixel(pixelType);
    if (pixelBytes == 0U || !hasSameExtent(component, width, height))
    {
        return view;
    }

    const auto* src = static_cast<const std::uint8_t*>(component.GetData());
    if (src == nullptr)
    {
        return view;
    }

    std::size_t stride = 0;
    if (!componentStride(component, pixelBytes, stride))
    {
        return view;
    }

    view.data = src;
    view.stride = stride;
    view.pixelType = pixelType;
    view.valid = true;
    return view;
}

[[nodiscard]] bool isFinitePoint(const Coord3DPoint& point) noexcept
{
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

}

std::optional<GraphicsScenePayload> BlazeAdapter::toScenePayload(
    const Pylon::CPylonDataContainer& container,
    const std::size_t frameIndex,
    const Options& options)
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
    const bool wantsRangeFrame = hasSceneContent(options.content, GraphicsSceneContent::RangeFrame);
    const bool wantsPointCloud = hasSceneContent(options.content, GraphicsSceneContent::PointCloud);
    if (!wantsRangeFrame && !wantsPointCloud)
    {
        return std::nullopt;
    }

    RangeFrame frame;
    if (wantsRangeFrame)
    {
        frame.width = static_cast<int>(width);
        frame.height = static_cast<int>(height);
        frame.zScaleMm = options.rotatePointCloudAroundX180 ? -1.0 : 1.0;
        frame.sensorType = "Basler blaze";
        frame.frameId = std::to_string(frameIndex);
        frame.zValues.resize(pixelCount);
        frame.xValues.resize(pixelCount);
        frame.yValues.resize(pixelCount);
    }

    PointCloudData cloud;
    if (wantsPointCloud)
    {
        cloud.xyz.reserve(pixelCount * 3U);
    }

    bool rangeAllValid = true;
    const auto intensity = findComponentByType(container, Pylon::ComponentType_Intensity);
    const ScalarComponentView pointColorSource = (wantsPointCloud && options.includePointCloudColors)
        ? scalarComponentView(intensity, width, height)
        : ScalarComponentView{};
    if (pointColorSource.valid)
    {
        cloud.rgb.reserve(pixelCount * 3U);
    }

    for (std::size_t y = 0; y < height; ++y)
    {
        const auto* row = reinterpret_cast<const Coord3DPoint*>(src + y * stride);
        const auto* intensityRow = pointColorSource.valid ? pointColorSource.data + y * pointColorSource.stride : nullptr;
        for (std::size_t x = 0; x < width; ++x)
        {
            const std::size_t index = orientedIndex(x, y, width, height, options);
            const Coord3DPoint& point = row[x];
            const bool valid = isFinitePoint(point);
            const float worldY = options.rotatePointCloudAroundX180 ? -point.y : point.y;
            const float worldZ = options.rotatePointCloudAroundX180 ? -point.z : point.z;

            if (wantsRangeFrame)
            {
                frame.xValues[index] = point.x;
                frame.yValues[index] = worldY;
                frame.zValues[index] = point.z;
                if (!valid)
                {
                    if (rangeAllValid)
                    {
                        frame.validMask.assign(pixelCount, 1U);
                        rangeAllValid = false;
                    }
                    frame.validMask[index] = 0U;
                }
            }

            if (wantsPointCloud)
            {
                if (!valid)
                {
                    continue;
                }

                cloud.xyz.push_back(point.x);
                cloud.xyz.push_back(worldY);
                cloud.xyz.push_back(worldZ);
                if (intensityRow != nullptr)
                {
                    const std::uint8_t gray = scalarToRgb8(readScalar(intensityRow, x, pointColorSource.pixelType),
                                                           pointColorSource.pixelType);
                    cloud.rgb.push_back(gray);
                    cloud.rgb.push_back(gray);
                    cloud.rgb.push_back(gray);
                }
            }
        }
    }

    if (wantsRangeFrame && options.includeRangeAuxiliaryChannels)
    {
        copyScalarComponent(intensity, width, height, frame.intensity, options);
    }

    const auto confidence = findComponentByType(container, Pylon::ComponentType_Confidence);
    if (wantsRangeFrame && options.includeRangeAuxiliaryChannels)
    {
        copyScalarComponent(confidence, width, height, frame.confidence, options);
    }

    GraphicsScenePayload payload;
    payload.content = options.content;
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
