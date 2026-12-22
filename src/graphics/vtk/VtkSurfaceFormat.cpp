#include "graphics/vtk/VtkSurfaceFormat.h"

#include "engine/VtkOutputRouting.h"

#include <QColorSpace>
#include <QSurfaceFormat>
#include <QVTKOpenGLNativeWidget.h>

#include <mutex>

namespace ge::vtk_surface_format
{
void configureDefaultSurfaceFormat()
{
    QSurfaceFormat surfaceFormat = QVTKOpenGLNativeWidget::defaultFormat();
    surfaceFormat.setSamples(0);
    surfaceFormat.setSwapInterval(0);
    surfaceFormat.setAlphaBufferSize(8);
    // Explicit sRGB: without it, surfaces created from the default before and after a
    // monitor migration can carry different color-space metadata and present with
    // intermittent gamma-shifted flashes (#749).
    surfaceFormat.setColorSpace(QColorSpace::SRgb);
    QSurfaceFormat::setDefaultFormat(surfaceFormat);
}

void installDefaultSurfaceFormat()
{
    static std::once_flag installOnce;
    std::call_once(installOnce, []()
    {
        // OpenGL context failures are reported while the first VTK view initializes.
        VtkOutputRouting::installQtLogging();
        configureDefaultSurfaceFormat();
    });
}
} // namespace ge::vtk_surface_format
