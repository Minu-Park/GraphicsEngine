#include "engine/settings/GraphicsSettingsDialog.h"

#include <QDialog>
#include <QVBoxLayout>
#include <QWidget>

namespace
{
GraphicsEngineSettingsDialog::ShellFactory& shellFactoryStorage()
{
    static GraphicsEngineSettingsDialog::ShellFactory factory;
    return factory;
}
}

namespace GraphicsEngineSettingsDialog
{
ShellFactory setShellFactory(ShellFactory factory)
{
    ShellFactory previous = std::move(shellFactoryStorage());
    shellFactoryStorage() = std::move(factory);
    return previous;
}

Shell createShell(QWidget* parent, const QString& title)
{
    if (shellFactoryStorage())
    {
        Shell shell = shellFactoryStorage()(parent, title);
        if (shell.dialog != nullptr && shell.contentLayout != nullptr)
        {
            if (shell.contentParent == nullptr)
            {
                shell.contentParent = shell.dialog;
            }
            shell.dialog->setObjectName(QStringLiteral("GraphicsSettingsDialog"));
            shell.dialog->setModal(false);
            shell.dialog->setWindowModality(Qt::NonModal);
            shell.dialog->setAttribute(Qt::WA_QuitOnClose, false);
            if (shell.dialog->windowTitle().isEmpty())
            {
                shell.dialog->setWindowTitle(title);
            }
            return shell;
        }
        if (shell.dialog != nullptr)
        {
            delete shell.dialog;
        }
    }

    auto* dialog = new QDialog(parent);
    dialog->setObjectName(QStringLiteral("GraphicsSettingsDialog"));
    dialog->setWindowTitle(title);
    dialog->setModal(false);
    dialog->setWindowModality(Qt::NonModal);
    dialog->setAttribute(Qt::WA_QuitOnClose, false);
    auto* layout = new QVBoxLayout(dialog);
    layout->setObjectName(QStringLiteral("GraphicsSettingsDialogLayout"));
    layout->setProperty("layoutRole", "flush");
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    return {dialog, dialog, layout};
}
}
