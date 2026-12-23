#include "backend/GraphicsEngine.h"
#include "backend/GraphicsSharedBroker.h"
#include "frameplane/GraphicsFramePlaneHost.h"

#include <QCoreApplication>

#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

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
