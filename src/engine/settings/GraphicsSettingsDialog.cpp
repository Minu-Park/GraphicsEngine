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

/** The rules every settings dialog follows, whoever built its shell. */
void applyDialogContract(QDialog& dialog, QWidget* parent)
{
    dialog.setObjectName(QStringLiteral("GraphicsSettingsDialog"));
    if (dialog.parentWidget() != parent)
    {
        dialog.setParent(parent, dialog.windowFlags());
    }
    dialog.setModal(false);
    dialog.setWindowModality(Qt::NonModal);
    dialog.setAttribute(Qt::WA_QuitOnClose, false);
    // The viewer reopens the same dialog, so closing it only hides it.
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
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
            applyDialogContract(*shell.dialog, parent);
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
    applyDialogContract(*dialog, parent);
    dialog->setWindowTitle(title);
    auto* layout = new QVBoxLayout(dialog);
    layout->setObjectName(QStringLiteral("GraphicsSettingsDialogLayout"));
    layout->setProperty("layoutRole", "flush");
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    return {dialog, dialog, layout};
}
}
