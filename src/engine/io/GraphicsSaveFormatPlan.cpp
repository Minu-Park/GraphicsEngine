#include "GraphicsSaveFormatPlan.h"
#include "GraphicsFileIOUtilities.h"
#include "GraphicsImageFileWriter.h"
#include "GraphicsSaveProfiler.h"
#include "GraphicsSceneFileIO.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QRegularExpression>

namespace
{
QString translateFilter(const char* text)
{
    return QCoreApplication::translate("GraphicsEngine", text);
}

/** @brief One scene format's extension, offer gate, dialog label and owning writer. */
struct SceneFormat
{
    const char* extension;
    const char* filter;
    bool GraphicsSaveFormatPlan::Offer::* available;
    bool completeFrame;
    GraphicsFileSaveResult (*write)(const GraphicsFrame&, const QString&, GraphicsDisplayMode);
};

const SceneFormat sceneFormats[] = {
    {"gfd", "GraphicsFrame (*.gfd)", &GraphicsSaveFormatPlan::Offer::hasGraphicsFrame, true,
     [](const GraphicsFrame& frame, const QString& path, GraphicsDisplayMode)
     { return GraphicsSceneFileIO::saveGraphicsFrame(frame, path); }},
#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
    {"ply", "PLY (ASCII 3D) (*.ply)", &GraphicsSaveFormatPlan::Offer::hasPly, false,
     [](const GraphicsFrame& frame, const QString& path, GraphicsDisplayMode mode)
     { return GraphicsSceneFileIO::savePly(frame, path, mode); }},
    {"vtp", "VTP (VTK XML PolyData) (*.vtp)", &GraphicsSaveFormatPlan::Offer::hasVtp, false,
     [](const GraphicsFrame& frame, const QString& path, GraphicsDisplayMode mode)
     { return GraphicsSceneFileIO::saveVtp(frame, path, mode); }},
    {"vts", "VTS (VTK XML StructuredGrid) (*.vts)", &GraphicsSaveFormatPlan::Offer::hasVts, false,
     [](const GraphicsFrame& frame, const QString& path, GraphicsDisplayMode)
     { return GraphicsSceneFileIO::saveVts(frame, path); }},
    {"vti", "VTI (VTK XML ImageData) (*.vti)", &GraphicsSaveFormatPlan::Offer::hasVti, false,
     [](const GraphicsFrame& frame, const QString& path, GraphicsDisplayMode)
     { return GraphicsSceneFileIO::saveVti(frame, path); }},
#endif
};

/** @brief Adds offered scene formats in catalog order for one frame scope. */
void appendSceneFilters(QStringList& filters, const GraphicsSaveFormatPlan::Offer& offer,
                        const bool completeFrame)
{
    for (const auto& format : sceneFormats)
    {
        if (format.completeFrame == completeFrame && offer.*(format.available))
            filters << translateFilter(format.filter);
    }
}

void appendImageFilters(QStringList& filters,
                        const GraphicsSaveFormatPlan::Offer& offer,
                        const QStringList& imageFilters)
{
    if (offer.hasImage)
    {
        filters << imageFilters;
    }
}
} // namespace

namespace GraphicsSaveFormatPlan
{
bool prefersGraphicsFrameDefault(const GraphicsDisplayMode mode) noexcept
{
    return mode == GraphicsDisplayMode::Surface3D
        || mode == GraphicsDisplayMode::PointCloud3D;
}

QString defaultExtension(const GraphicsDisplayMode mode, const Offer& offer)
{
    if (prefersGraphicsFrameDefault(mode) && offer.hasGraphicsFrame)
    {
        return QLatin1String(sceneFormats[0].extension);
    }
    if (offer.hasImage)
    {
        return QStringLiteral("png");
    }
    for (const auto& format : sceneFormats)
    {
        if (offer.*(format.available)) return QLatin1String(format.extension);
    }
    return {};
}

QString extensionForFilter(const QString& filter)
{
    static const QRegularExpression pattern(QStringLiteral(R"(\*\.([A-Za-z0-9]+))"));
    return pattern.match(filter).captured(1).toLower();
}

QStringList filters(const GraphicsDisplayMode mode,
                    const Offer& offer,
                    const QStringList& imageFilters)
{
    QStringList result;
    if (prefersGraphicsFrameDefault(mode))
    {
        appendSceneFilters(result, offer, true);
        appendSceneFilters(result, offer, false);
    }
    else
    {
        appendImageFilters(result, offer, imageFilters);
        appendSceneFilters(result, offer, true);
        appendSceneFilters(result, offer, false);
    }
    result << QStringLiteral("All Files (*)");
    return result;
}

Prepared prepare(const GraphicsDisplayMode mode,
                 const Action action,
                 const GraphicsSaveSnapshot& snapshot)
{
    Prepared prepared;
    prepared.mode = mode;
    prepared.action = action;
    const bool hasImage = snapshot.image.isValid()
        && !prefersGraphicsFrameDefault(mode);
    if (action == Action::CurrentImage)
    {
        prepared.offer.hasImage = hasImage;
        if (!hasImage)
        {
            return prepared;
        }
        if (const int bits = snapshot.image.wideScalarBits())
        {
            prepared.defaultExtension = QStringLiteral("tif");
            prepared.filters = {QCoreApplication::translate(
                "GraphicsEngine", "TIFF (native %1-bit) (*.tif *.tiff)").arg(bits)};
        }
        else
        {
            prepared.defaultExtension = QStringLiteral("png");
            prepared.filters = GraphicsImageFileWriter::saveFileFilterEntries(
                snapshot.image.isGrayscale());
            prepared.filters << QStringLiteral("All Files (*)");
        }
        return prepared;
    }

    prepared.offer.hasGraphicsFrame = snapshot.hasFrame() || snapshot.hasScene();
#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
    const GraphicsRangeHandle range = snapshot.selectedRange();
    const bool hasRangeExport = range && range->canDerivePointCloud();
    // These formats hold points. A cloud or a surface without any is only kept by GFD.
    const auto hasPoints = [](const auto& geometry) { return geometry && geometry->pointCount != 0U; };
    prepared.offer.hasPly = hasPoints(snapshot.selectedSurface()) || hasPoints(snapshot.selectedPointCloud())
        || hasRangeExport;
    prepared.offer.hasVtp = prepared.offer.hasPly;
    prepared.offer.hasVts = hasRangeExport;
    prepared.offer.hasVti = hasRangeExport
        && GraphicsSceneFileIO::supportsVtiGrid(*range);
#endif
    const QStringList imageFilters = hasImage
        ? GraphicsImageFileWriter::saveFileFilterEntries(snapshot.image.isGrayscale())
        : QStringList{};
    prepared.offer.hasImage = !imageFilters.isEmpty();
    prepared.defaultExtension = defaultExtension(mode, prepared.offer);
    prepared.filters = filters(mode, prepared.offer, imageFilters);
    return prepared;
}

QString resolvedDestination(const Prepared& plan, const QString& path, const QString& selectedFilter)
{
    if (path.trimmed().isEmpty()) return path;
    QString extension = extensionForFilter(selectedFilter);
    if (extension.isEmpty()) extension = plan.defaultExtension;
    return extension.isEmpty() ? path : GraphicsFileIO::withDefaultExtension(path, extension);
}

GraphicsFileSaveResult execute(const Request& request)
{
    GraphicsFileSaveResult result;
    const auto& plan = request.plan;
    if (request.destination.trimmed().isEmpty())
    {
        result.error = translateFilter("The destination path is empty.");
        return result;
    }
    QString destination;
    QString extension;
    {
        GraphicsSaveProfiler::StageTimer stage("plan.resolve");
        destination = resolvedDestination(plan, request.destination, request.selectedFilter);
        extension = QFileInfo(destination).suffix().toLower();
    }
    if (extension.isEmpty())
    {
        result.error = translateFilter("The selected format is not available for the current data.");
        return result;
    }
    const auto& snapshot = request.snapshot;

    if (plan.action == Action::CurrentImage)
    {
        if (!plan.offer.hasImage || !snapshot.image.isValid())
        {
            result.error = translateFilter("The selected format is not available for the current data.");
            return result;
        }
        if (snapshot.image.wideScalarBits() != 0)
        {
            if (!snapshot.image.nativeImage)
            {
                result.error = translateFilter("The selected format is not available for the current data.");
                return result;
            }
            return GraphicsImageFileWriter::saveImage(snapshot.image.nativeImage, destination);
        }
        if (!GraphicsImageFileWriter::isSupportedExtension(extension))
        {
            result.error = translateFilter("The selected format is not available for the current data.");
            return result;
        }
        QImage image;
        {
            GraphicsSaveProfiler::StageTimer stage("image.render");
            image = snapshot.image.render();
        }
        if (image.isNull()
            || !GraphicsImageFileWriter::isSupportedExtension(extension, image))
        {
            result.error = translateFilter("The selected format is not available for the current data.");
            return result;
        }
        return GraphicsImageFileWriter::saveImage(image, destination);
    }

    for (const auto& format : sceneFormats)
    {
        if (extension != QLatin1String(format.extension)) continue;
        if (!(plan.offer.*(format.available)))
        {
            result.error = translateFilter("The selected format is not available for the current data.");
            return result;
        }
        if (format.completeFrame && QLatin1String(format.extension) == QLatin1String("gfd")
            && snapshot.hasScene())
        {
            // GFD saves the whole scene: every source root with its own metadata and resources.
            std::vector<GraphicsSceneFileSource> sources;
            sources.reserve(snapshot.scene.sources.size());
            for (const GraphicsSourceSnapshot& source : snapshot.scene.sources)
                sources.push_back({source.descriptor, source.root});
            return GraphicsSceneFileIO::saveGraphicsScene(sources, destination);
        }
        if (format.completeFrame)
        {
            if (!snapshot.hasFrame())
            {
                result.error = translateFilter("The selected format is not available for the current data.");
                return result;
            }
            if (!snapshot.hasFrameOverrides())
            {
                return format.write(*snapshot.frame, destination, plan.mode);
            }
            GraphicsSaveProfiler::StageTimer stage("frame.materialize");
            const GraphicsFrame frame = snapshot.materializeFrame();
            return format.write(frame, destination, plan.mode);
        }
        GraphicsSaveProfiler::StageTimer stage("frame.materialize");
        const GraphicsFrame selected = snapshot.materializeSelection();
        return format.write(selected, destination, plan.mode);
    }
    if (prefersGraphicsFrameDefault(plan.mode)
        && GraphicsImageFileWriter::isSupportedExtension(extension))
    {
        result.error = translateFilter("Image export is unavailable in 3D mode.");
        return result;
    }
    if (plan.offer.hasImage && GraphicsImageFileWriter::isSupportedExtension(extension))
    {
        QImage image;
        {
            GraphicsSaveProfiler::StageTimer stage("image.render");
            image = snapshot.image.render();
        }
        if (image.isNull()
            || !GraphicsImageFileWriter::isSupportedExtension(extension, image))
        {
            result.error = translateFilter("The selected format is not available for the current data.");
            return result;
        }
        return GraphicsImageFileWriter::saveImage(image, destination);
    }
    result.error = translateFilter("The selected format is not available for the current data.");
    return result;
}
} // namespace GraphicsSaveFormatPlan
