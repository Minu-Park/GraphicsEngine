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
        appendImageFilters(result, offer, imageFilters);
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

GraphicsFileSaveResult save(const GraphicsDisplayMode mode,
                            const Offer& offer,
                            const GraphicsFrame& frame,
                            const GraphicsFrame& selectedFrame,
                            const QImage& image,
                            const QString& path,
                            const QString& selectedFilter)
{
    GraphicsFileSaveResult result;
    if (path.trimmed().isEmpty())
    {
        result.error = translateFilter("The destination path is empty.");
        return result;
    }
    QString extension;
    {
        GraphicsSaveProfiler::StageTimer stage("plan.resolve");
        extension = QFileInfo(path).suffix().toLower();
        if (extension.isEmpty())
        {
            extension = extensionForFilter(selectedFilter);
            if (extension.isEmpty()) extension = defaultExtension(mode, offer);
        }
    }
    if (!extension.isEmpty())
    {
        GraphicsSaveProfiler::StageTimer stage("plan.write");
        const QString destination = GraphicsFileIO::withDefaultExtension(path, extension);
        for (const auto& format : sceneFormats)
        {
            if (extension != QLatin1String(format.extension)) continue;
            if (offer.*(format.available))
                return format.write(format.completeFrame ? frame : selectedFrame, destination, mode);
            result.error = translateFilter("The selected format is not available for the current data.");
            return result;
        }
        if (offer.hasImage && !image.isNull()
            && GraphicsImageFileWriter::isSupportedExtension(extension, image))
            return GraphicsImageFileWriter::saveImage(image, destination);
    }
    result.error = translateFilter("The selected format is not available for the current data.");
    return result;
}
} // namespace GraphicsSaveFormatPlan
