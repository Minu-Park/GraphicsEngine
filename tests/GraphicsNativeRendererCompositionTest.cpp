#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedBroker.h"
#include "engine/GraphicsViewer.h"
#include "engine/analysis/MeasurementSnapshot.h"
#include "frameplane/GraphicsFramePlaneHost.h"

#include <QCoreApplication>
#include <QImage>

#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // Calls into the Viewer library without a window or a GPU. Without a call, a linker may drop the library
    // and this test would no longer cover both libraries in one process.
    QImage pixels(2, 1, QImage::Format_Grayscale8);
    pixels.scanLine(0)[0] = 10;
    pixels.scanLine(0)[1] = 30;
    AnalysisRequest request;
    request.mode = AnalysisMode::Measure;
    request.sourceKind = AnalysisSourceKind::Image;
    request.region.shape = AnalysisRegionShape::Rectangle;
    request.region.center = QPointF(0.5, 0.0);
    request.region.width = 2;
    request.region.height = 1;
    const AnalysisResult result = GraphicsViewer::calculateSnapshotAnalysis(
        request, MeasurementSnapshot::fromImage(QStringLiteral("source"), 1, pixels));
    if (!result.isReady() || !result.dataset || result.dataset->statistics.empty()
        || result.dataset->statistics.front().mean != 20.0) {
        std::cerr << "Viewer analysis failed: " << result.diagnostic.toStdString() << '\n';
        return 1;
    }

    GraphicsEngine engine(GraphicsEngine::Config{8U * 1024U * 1024U});
    GraphicsSharedBroker broker(engine);
    std::string error;
    auto host = GraphicsFramePlane::GraphicsFramePlaneHost::create(broker, {}, &error);
    if (!host) {
        std::cerr << "Native FramePlane Host failed: " << error << '\n';
        return 1;
    }
    host.value()->shutdown();
    return 0;
}
