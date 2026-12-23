#pragma once

#include "GraphicsSceneFileLoader.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/range/GeometryRangeBuilder.h"

namespace GraphicsSceneFileLoaderDetail
{
using GraphicsFileIO::kImportedGeometryGroup;

void setFrameMetadata(GraphicsFrameAssembler& builder, const QString& path);

GraphicsFrameFileLoadResult finishPointCloudLoad(
    GraphicsFrameAssembler& builder,
    const QString& path,
    PointCloudData cloud);

bool validDepthImportOptions(const DepthRasterImportOptions& options);

GraphicsFrameFileLoadResult invalidDepthImportOptions();

std::size_t checkedDepthSampleCount(const int width, const int height) noexcept;

GraphicsFrameFileLoadResult unaddressableDepthRaster();

GraphicsFrameFileLoadResult depthPayloadIncomplete(const QString& diagnostic);

bool reserveDepthBuffers(
    GraphicsFrameAssembler& builder,
    const std::size_t sampleCount,
    const bool retainRaw,
    GraphicsWriteRegion<float>& zRegion,
    GraphicsWriteRegion<std::uint8_t>& maskRegion,
    GraphicsWriteRegion<std::uint16_t>& rawRegion,
    GraphicsFrameError& frameError,
    QString& diagnostic);

void writeDepthSample(
    const std::size_t index,
    const double raw,
    const DepthRasterImportOptions& options,
    const bool retainRaw,
    float* const zData,
    std::uint8_t* const maskData,
    std::uint16_t* const rawData) noexcept;

GraphicsFrameFileLoadResult finishDepthRaster(
    GraphicsFrameAssembler& builder,
    const QString& filePath,
    const int width,
    const int height,
    const std::uint8_t rangeBits,
    const bool retainRaw,
    const DepthRasterImportOptions& options,
    GraphicsWriteRegion<float>&& zRegion,
    GraphicsWriteRegion<std::uint8_t>&& maskRegion,
    GraphicsWriteRegion<std::uint16_t>&& rawRegion);

template <typename Geometry>
GraphicsFrameError tryAddOrganizedRange(
    GraphicsFrameAssembler& builder,
    const Geometry& geometry)
{
    auto range = GeometryRangeBuilder::restoreGrid(builder, geometry);
    if (!range)
    {
        return range.error() == GraphicsFrameError::InvalidInput
            ? GraphicsFrameError::None
            : range.error();
    }
    builder.addRange("range", std::move(range).value(), "Range", kImportedGeometryGroup);
    return GraphicsFrameError::None;
}

GraphicsFrameFileLoadResult loadGeometry(const QString& filePath, GraphicsFrameContext& context);

GraphicsFrameFileLoadResult loadVtkDepthPng(
    const QString& filePath,
    GraphicsFrameContext& context,
    const DepthRasterImportOptions& options);
} // namespace GraphicsSceneFileLoaderDetail
