#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedBroker.h"
#include "engine/GraphicsViewer.h"
#include "frameplane/GraphicsFramePlaneHost.h"

#include <QColorSpace>
#include <QCoreApplication>
#include <QSurfaceFormat>

#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // Exercise an actual Viewer symbol without opening a window or using OpenGL.
    GraphicsViewer::configureDefaultSurfaceFormat();
    if (QSurfaceFormat::defaultFormat().colorSpace() != QColorSpace(QColorSpace::SRgb)) {
        std::cerr << "Viewer did not configure the expected surface format.\n";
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
