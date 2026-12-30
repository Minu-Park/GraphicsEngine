#pragma once

#include "GraphicsSceneFileLoader.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/io/GraphicsFileIOUtilities.h"
#include "engine/range/GeometryRangeBuilder.h"

class QFile;
class QByteArray;

namespace GraphicsSceneFileLoaderDetail
{
using GraphicsFileIO::kImportedGeometryGroup;
using GraphicsFileIO::setFileMetadata;

/**
 * Publishes the point cloud or surface of a file, the only resource of `builder`. If its points form a regular grid,
 * the frame also gets the Range that has these heights.
 */
GraphicsFrameFileLoadResult finishGeometryLoad(
    GraphicsFrameContext& context, GraphicsFrameAssembler& builder, const QString& path);

/** Reads a PNM header or ASCII sample token, skipping comments and whitespace. */
bool readPnmToken(QFile& file, QByteArray& token);

bool validDepthImportOptions(const DepthRasterImportOptions& options);

GraphicsFrameFileLoadResult invalidDepthImportOptions();

std::size_t checkedDepthSampleCount(const int width, const int height) noexcept;

GraphicsFrameFileLoadResult unaddressableDepthRaster();

GraphicsFrameFileLoadResult depthPayloadIncomplete(const QString& diagnostic);

/** The samples of a depth raster as the file stores them, in one or two bytes each. */
class DepthRasterSamples final
{
public:
    /** Tells why there is no memory, or None. */
    [[nodiscard]] GraphicsFrameError reserve(GraphicsFrameAssembler& builder, std::size_t count, bool twoBytes);

    void set(const std::size_t index, const std::uint16_t code) noexcept
    {
        if (m_words.isOpen()) m_words[index] = code;
        else m_bytes[index] = static_cast<std::uint8_t>(code);
    }

private:
    friend GraphicsFrameFileLoadResult finishDepthRaster(GraphicsFrameAssembler&, const QString&, int, int, std::uint8_t,
                                                         const DepthRasterImportOptions&, DepthRasterSamples&&);
    GraphicsWriteRegion<std::uint8_t> m_bytes;
    GraphicsWriteRegion<std::uint16_t> m_words;
};

GraphicsFrameFileLoadResult depthStorageRefused(GraphicsFrameError error);

/** Publishes the samples as a Range, with the import options as its calibration. */
GraphicsFrameFileLoadResult finishDepthRaster(
    GraphicsFrameAssembler& builder,
    const QString& filePath,
    int width,
    int height,
    std::uint8_t significantBits,
    const DepthRasterImportOptions& options,
    DepthRasterSamples&& samples);

GraphicsFrameFileLoadResult loadGeometry(const QString& filePath, GraphicsFrameContext& context);

GraphicsFrameFileLoadResult loadVtkDepthPng(
    const QString& filePath,
    GraphicsFrameContext& context,
    const DepthRasterImportOptions& options);
} // namespace GraphicsSceneFileLoaderDetail
