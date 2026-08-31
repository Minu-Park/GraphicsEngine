#pragma once

/**
 * @file GraphicsSceneFileLoader.h
 * @brief Converts supported offline 3D files into owned neutral scene data.
 */

#include "engine/GraphicsSceneTypes.h"

#include <QString>
#include <QStringList>

enum class GraphicsSceneFileKind
{
    Unknown,
    PG3D,
    DepthRaster,
    GocatorRangeCsv,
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

struct GraphicsSceneFileLoadResult
{
    GraphicsScene3D scene;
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
    [[nodiscard]] static QStringList supportedExtensions();
    [[nodiscard]] static bool supportsFile(const QString& filePath);
    [[nodiscard]] static GraphicsSceneFileLoadResult load(
        const QString& filePath,
        const DepthRasterImportOptions& depthOptions = {});
};
