#include "engine/io/GraphicsSaveFormatPlan.h"

#include <QtTest/QtTest>

class GraphicsSaveFormatPlanTests final : public QObject
{
    Q_OBJECT

private slots:
    void twoDDefaultsToPngAndKeepsGfdLater();
    void threeDDefaultsToGfdThenInterchange();
    void twoDWithoutImageFallsBackToGfd();
    void resolvesSelectedFilterExtension();
};

void GraphicsSaveFormatPlanTests::twoDDefaultsToPngAndKeepsGfdLater()
{
    GraphicsSaveFormatPlan::Offer offer;
    offer.hasGraphicsFrame = true;
    offer.hasImage = true;
    offer.hasPly = true;
    offer.hasVtp = true;
    const QStringList imageFilters{QStringLiteral("PNG (lossless) (*.png)")};

    QCOMPARE(GraphicsSaveFormatPlan::defaultExtension(GraphicsDisplayMode::Image2D, offer),
             QStringLiteral("png"));
    QCOMPARE(GraphicsSaveFormatPlan::defaultExtension(GraphicsDisplayMode::Range2D, offer),
             QStringLiteral("png"));

    const QStringList filters = GraphicsSaveFormatPlan::filters(
        GraphicsDisplayMode::Image2D, offer, imageFilters);
    QCOMPARE(filters.constFirst(), QStringLiteral("PNG (lossless) (*.png)"));
    QVERIFY(filters.contains(QStringLiteral("GraphicsFrame (*.gfd)")));
    QCOMPARE(filters.indexOf(QStringLiteral("PNG (lossless) (*.png)")), 0);
    QCOMPARE(filters.indexOf(QStringLiteral("GraphicsFrame (*.gfd)")), 1);
    QCOMPARE(filters.indexOf(QStringLiteral("PLY (ASCII 3D) (*.ply)")), 2);
}

void GraphicsSaveFormatPlanTests::threeDDefaultsToGfdThenInterchange()
{
    GraphicsSaveFormatPlan::Offer offer;
    offer.hasGraphicsFrame = true;
    offer.hasImage = true;
    offer.hasPly = true;
    offer.hasVtp = true;
    offer.hasVts = true;
    offer.hasVti = true;
    const QStringList imageFilters{QStringLiteral("PNG (lossless) (*.png)")};

    QCOMPARE(GraphicsSaveFormatPlan::defaultExtension(GraphicsDisplayMode::Surface3D, offer),
             QStringLiteral("gfd"));
    QCOMPARE(GraphicsSaveFormatPlan::defaultExtension(GraphicsDisplayMode::PointCloud3D, offer),
             QStringLiteral("gfd"));

    const QStringList filters = GraphicsSaveFormatPlan::filters(
        GraphicsDisplayMode::Surface3D, offer, imageFilters);
    QCOMPARE(filters.constFirst(), QStringLiteral("GraphicsFrame (*.gfd)"));
    QCOMPARE(filters.indexOf(QStringLiteral("PLY (ASCII 3D) (*.ply)")), 1);
    QCOMPARE(filters.indexOf(QStringLiteral("VTP (VTK XML PolyData) (*.vtp)")), 2);
    QCOMPARE(filters.indexOf(QStringLiteral("VTS (VTK XML StructuredGrid) (*.vts)")), 3);
    QCOMPARE(filters.indexOf(QStringLiteral("VTI (VTK XML ImageData) (*.vti)")), 4);
    QCOMPARE(filters.indexOf(QStringLiteral("PNG (lossless) (*.png)")), 5);
}

void GraphicsSaveFormatPlanTests::twoDWithoutImageFallsBackToGfd()
{
    GraphicsSaveFormatPlan::Offer offer;
    offer.hasGraphicsFrame = true;
    QCOMPARE(GraphicsSaveFormatPlan::defaultExtension(GraphicsDisplayMode::Range2D, offer),
             QStringLiteral("gfd"));
    const QStringList filters = GraphicsSaveFormatPlan::filters(
        GraphicsDisplayMode::Range2D, offer, {});
    QCOMPARE(filters.constFirst(), QStringLiteral("GraphicsFrame (*.gfd)"));
}

void GraphicsSaveFormatPlanTests::resolvesSelectedFilterExtension()
{
    QCOMPARE(GraphicsSaveFormatPlan::extensionForFilter(QStringLiteral("GraphicsFrame (*.gfd)")),
             QStringLiteral("gfd"));
    QCOMPARE(GraphicsSaveFormatPlan::extensionForFilter(QStringLiteral("JPEG (*.jpg *.jpeg)")),
             QStringLiteral("jpg"));
    QVERIFY(GraphicsSaveFormatPlan::extensionForFilter(QStringLiteral("All Files (*)")).isEmpty());
}

QTEST_GUILESS_MAIN(GraphicsSaveFormatPlanTests)
#include "GraphicsSaveFormatPlanTests.moc"
