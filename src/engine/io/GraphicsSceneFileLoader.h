#pragma once

/**
 * @file GraphicsSceneFileLoader.h
 * @brief Converts supported offline files into owned GraphicsFrame data.
 */

#include "engine/GraphicsSceneTypes.h"
#include "engine/GraphicsFrame.h"

#include <QString>
#include <QStringList>

enum class GraphicsSceneFileKind
{
    Unknown,
    GraphicsFrameFile,
    DepthRaster,
    ThirdPartyRangeCsv,
    PointCloud,
    SurfaceMesh
};

enum class GraphicsSceneFileError
{
    None,
    UnsupportedExtension,
    FileNotFound,
    OpenFailed,
    DecodeFailed,
    UnsupportedDimensions,
    UnsupportedChannels,
    UnsupportedTopology,
    InvalidData
};

struct DepthRasterImportOptions
{
    double xPitchMm = 1.0;
    double yPitchMm = 1.0;
    double zScaleMmPerUnit = 1.0;
    double zOffsetMm = 0.0;
    bool hasInvalidRawValue = false;
    double invalidRawValue = 0.0;
};

struct GraphicsFrameFileLoadResult
{
    GraphicsFrame frame;
    std::optional<GraphicsDisplayMode> suggestedDisplayMode;
    GraphicsSceneFileKind kind = GraphicsSceneFileKind::Unknown;
    GraphicsSceneFileError error = GraphicsSceneFileError::None;
    QString diagnostic;

    [[nodiscard]] bool succeeded() const noexcept
    {
        return error == GraphicsSceneFileError::None;
    }
};

class GraphicsSceneFileLoader final
{
public:
    /** @brief Returns explicit scene-import patterns, including PNG/PGM/PNM depth input. */
    [[nodiscard]] static QStringList supportedExtensions();
    /** @brief Checks the explicit scene-import route without probing file contents. */
    [[nodiscard]] static bool supportsFile(const QString& filePath);
    /** @brief Imports PNG/PGM/PNM as depth; TIFF retains its native image resources. */
    [[nodiscard]] static GraphicsFrameFileLoadResult load(
        const QString& filePath,
        const DepthRasterImportOptions& depthOptions = {});
};
