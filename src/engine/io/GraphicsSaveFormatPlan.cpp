#include "GraphicsSaveFormatPlan.h"

#include <QCoreApplication>
#include <QRegularExpression>

namespace
{
QString translateFilter(const char* text)
{
    return QCoreApplication::translate("GraphicsEngine", text);
}

void appendInterchange(QStringList& filters, const GraphicsSaveFormatPlan::Offer& offer)
{
    if (offer.hasPly)
    {
        filters << translateFilter("PLY (ASCII 3D) (*.ply)");
    }
    if (offer.hasVtp)
    {
        filters << translateFilter("VTP (VTK XML PolyData) (*.vtp)");
    }
    if (offer.hasVts)
    {
        filters << translateFilter("VTS (VTK XML StructuredGrid) (*.vts)");
    }
    if (offer.hasVti)
    {
        filters << translateFilter("VTI (VTK XML ImageData) (*.vti)");
    }
}

void appendGraphicsFrame(QStringList& filters, const GraphicsSaveFormatPlan::Offer& offer)
{
    if (offer.hasGraphicsFrame)
    {
        filters << translateFilter("GraphicsFrame (*.gfd)");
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
        return QStringLiteral("gfd");
    }
    if (offer.hasImage)
    {
        return QStringLiteral("png");
    }
    if (offer.hasGraphicsFrame)
    {
        return QStringLiteral("gfd");
    }
    if (offer.hasPly)
    {
        return QStringLiteral("ply");
    }
    if (offer.hasVtp)
    {
        return QStringLiteral("vtp");
    }
    if (offer.hasVts)
    {
        return QStringLiteral("vts");
    }
    if (offer.hasVti)
    {
        return QStringLiteral("vti");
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
        appendGraphicsFrame(result, offer);
        appendInterchange(result, offer);
        appendImageFilters(result, offer, imageFilters);
    }
    else
    {
        appendImageFilters(result, offer, imageFilters);
        appendGraphicsFrame(result, offer);
        appendInterchange(result, offer);
    }
    result << QStringLiteral("All Files (*)");
    return result;
}
} // namespace GraphicsSaveFormatPlan
