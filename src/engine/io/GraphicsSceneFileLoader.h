#pragma once

/**
 * @file GraphicsSceneFileLoader.h
 * @brief Converts supported offline files into owned GraphicsFrame data.
 */

#include "engine/GraphicsAllocation.h"
#include "engine/GraphicsFrame.h"
#include "engine/GraphicsFrameContext.h"
#include "engine/GraphicsSceneTypes.h"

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
    InvalidData,
    Capacity,
    Allocation,
    Disconnected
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
    GraphicsSceneFileKind kind = GraphicsSceneFileKind::Unknown;
    GraphicsSceneFileError error = GraphicsSceneFileError::None;
    GraphicsFrameError frameError = GraphicsFrameError::None;
    QString diagnostic;

    /** @brief Creates an empty failed load result with the caller's error, message and optional format kind. */
    [[nodiscard]] static GraphicsFrameFileLoadResult failure(
        const GraphicsSceneFileError error,
        const QString& diagnostic,
        const GraphicsSceneFileKind kind = GraphicsSceneFileKind::Unknown,
        const GraphicsFrameError frameError = GraphicsFrameError::None)
    {
        GraphicsFrameFileLoadResult result;
        result.error = error;
        result.frameError = frameError;
        result.diagnostic = diagnostic;
        result.kind = kind;
        return result;
    }

    /** @brief Maps a GraphicsFrameError admission/builder failure into a load result without silent fallback. */
    [[nodiscard]] static GraphicsFrameFileLoadResult frameFailure(
        const GraphicsFrameError frameError,
        const QString& diagnostic,
        const GraphicsSceneFileKind kind = GraphicsSceneFileKind::Unknown,
        const GraphicsSceneFileError fallbackError = GraphicsSceneFileError::InvalidData)
    {
        GraphicsSceneFileError sceneError = fallbackError;
        switch (frameError)
        {
        case GraphicsFrameError::Capacity:
            sceneError = GraphicsSceneFileError::Capacity;
            break;
        case GraphicsFrameError::Allocation:
            sceneError = GraphicsSceneFileError::Allocation;
            break;
        case GraphicsFrameError::Disconnected:
            sceneError = GraphicsSceneFileError::Disconnected;
            break;
        case GraphicsFrameError::None:
        case GraphicsFrameError::InvalidInput:
        case GraphicsFrameError::StaleGeneration:
        case GraphicsFrameError::UnsealedWrite:
            break;
        }
        return failure(sceneError, diagnostic, kind, frameError);
    }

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
    /** @brief Imports PNG/PGM/PNM as depth into @p context; TIFF retains its native image resources. */
    [[nodiscard]] static GraphicsFrameFileLoadResult load(
        const QString& filePath,
        GraphicsFrameContext& context,
        const DepthRasterImportOptions& depthOptions = {});
};
