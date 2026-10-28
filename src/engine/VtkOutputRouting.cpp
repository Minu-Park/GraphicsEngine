#include "VtkOutputRouting.h"

#include <QDebug>
#include <QString>

#include <vtkObjectFactory.h>
#include <vtkOutputWindow.h>

#include <mutex>

namespace
{
class GraphicsEngineVtkOutputWindow final : public vtkOutputWindow
{
public:
    vtkTypeMacro(GraphicsEngineVtkOutputWindow, vtkOutputWindow);

    static GraphicsEngineVtkOutputWindow* New();

    void DisplayText(const char* text) override
    {
        if (text == nullptr || *text == '\0')
        {
            return;
        }

        const QString message = QString::fromLocal8Bit(text).trimmed();
        if (!message.isEmpty())
        {
            qWarning().noquote() << QStringLiteral("[GraphicsEngine/VTK]") << message;
        }
    }
};

vtkStandardNewMacro(GraphicsEngineVtkOutputWindow);
} // namespace

void VtkOutputRouting::installQtLogging()
{
    static std::once_flag installOnce;
    std::call_once(installOnce, []()
    {
        auto* outputWindow = GraphicsEngineVtkOutputWindow::New();
        vtkOutputWindow::SetInstance(outputWindow);
        outputWindow->Delete();
    });
}
