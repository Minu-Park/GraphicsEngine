#include "GraphicsViewerBackendSelection.h"

#if defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
#include <QByteArray>
#include <QDebug>
#include <QtGlobal>
#endif

GraphicsViewerBackend configuredGraphicsViewerBackend()
{
#if defined(GRAPHICSENGINE_EXPERIMENTAL_DUAL_VIEWER)
    // No change to QML policy or to a running renderer. The format setup,
    // Viewer factories and derived worker all see the same startup choice.
    static const auto selected = [] {
        const auto choice = qgetenv("GRAPHICSENGINE_VIEWER_BACKEND").trimmed().toLower();
        if (choice == "rhi") {
            qInfo("GraphicsEngine 3D backend: RHI (startup choice)");
            return GraphicsViewerBackend::Rhi;
        }
        if (!choice.isEmpty() && choice != "vtk")
            qWarning("Unrecognized GRAPHICSENGINE_VIEWER_BACKEND; expected vtk or rhi. Using VTK.");
        qInfo("GraphicsEngine 3D backend: VTK (startup choice)");
        return GraphicsViewerBackend::Vtk;
    }();
    return selected;
#elif defined(GRAPHICSENGINE_EXPERIMENTAL_NATIVE_VIEWER)
    return GraphicsViewerBackend::Rhi;
#else
    return GraphicsViewerBackend::Vtk;
#endif
}
