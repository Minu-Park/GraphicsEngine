#pragma once

#include "data/GraphicsImageReader.h"

/**
 * @file GraphicsSaveSnapshot.h
 * @brief Immutable save input captured before the Save dialog.
 */

#include <GraphicsEngine/GraphicsFrame.h>
#include "data/GraphicsResourceHandle.h"
#include "engine/GraphicsSceneTypes.h"
#include "engine/GraphicsViewerTypes.h"
#include "engine/range/RangeFrameImageConverter.h"

#include <QImage>
#include <QSize>
#include <QString>

#include <memory>
#include <optional>
#include <string>

/** Source kind captured for a still-image save. */
enum class GraphicsSaveImageKind
{
    None,
    NativeImage,
    QImageSource,
    RangeFrameSource
};

/**
 * @brief Full-resolution still-image source and display settings for one save.
 * @details Captures shared source ownership and display mappings. It does not
 *          convert pixels until render() is called after the destination is known.
 */
struct GraphicsSaveImageSource
{
    GraphicsSaveImageKind kind = GraphicsSaveImageKind::None;
    GraphicsImageHandle nativeImage;
    QImage sourceImage;
    GraphicsRangeHandle rangeFrame;
    RangeFrameChannel rangeChannel = RangeFrameChannel::Range;
    RangeImageDisplayOptions rangeOptions;
    ImageColorView colorView;
    ImageColorView scalarWindow;

    [[nodiscard]] bool isValid() const noexcept;
    [[nodiscard]] int wideScalarBits() const noexcept;
    [[nodiscard]] bool isGrayscale() const;
    [[nodiscard]] QSize size() const;
    /** Renders the full-resolution export image. */
    [[nodiscard]] QImage render() const;
};

/** Active resources captured for selected-resource scene exports. */
struct GraphicsSaveSelection
{
    std::string rangeId;
    std::optional<InitialView3D> rangeView;
    std::string pointCloudId;
    std::optional<InitialView3D> pointCloudView;
    std::string surfaceId;
    std::optional<InitialView3D> surfaceView;
};

/**
 * @brief Immutable frame, selection and still-image owners for one Save action.
 * @details The base frame is shared, never deep-copied at capture time. The
 *          active views are held separately and are applied only when a selected
 *          writer requires a materialized frame.
 */
struct GraphicsSaveSnapshot
{
    std::shared_ptr<const GraphicsFrame> frame;
    /** Every populated source root in descriptor order, captured at click time for whole-scene GFD. */
    GraphicsSceneSnapshot scene;
    GraphicsSaveSelection selected;
    GraphicsSaveImageSource image;
    /** Why the captured data could not be detached from device memory; empty on success. */
    QString captureError;

    [[nodiscard]] bool hasFrame() const noexcept;
    [[nodiscard]] bool hasScene() const noexcept { return !scene.sources.empty(); }
    /** The selected resources of the frame, or empty handles. */
    [[nodiscard]] GraphicsRangeHandle selectedRange() const noexcept;
    [[nodiscard]] GraphicsPointCloudHandle selectedPointCloud() const noexcept;
    [[nodiscard]] GraphicsSurfaceHandle selectedSurface() const noexcept;
    [[nodiscard]] bool hasFrameOverrides() const;
    /** Returns the complete frame with active views, sharing immutable samples without copying. */
    [[nodiscard]] GraphicsFrame materializeFrame() const;
    /** Returns only the active resources for geometry/scene exports, sharing immutable samples without copying. */
    [[nodiscard]] GraphicsFrame materializeSelection() const;
};
