#pragma once

#include "GraphicsEnginePresentationExport.h"

#include <QLayout>
#include <QString>

#include <functional>

class QDialog;
class QWidget;

namespace GraphicsEngineSettingsDialog
{
struct Shell
{
    QDialog* dialog = nullptr;
    QWidget* contentParent = nullptr;
    QLayout* contentLayout = nullptr;
};

using ShellFactory = std::function<Shell(QWidget* parent, const QString& title)>;

/** Installs a host dialog shell factory (e.g. a themed dialog shell). Returns previous factory. */
GRAPHICSENGINEPRESENTATION_EXPORT ShellFactory setShellFactory(ShellFactory factory);

/**
 * Creates a modeless dialog shell via the host factory, or a plain Qt QDialog fallback.
 * The dialog always belongs to `parent` and is hidden, not deleted, when it is closed.
 */
GRAPHICSENGINEPRESENTATION_EXPORT Shell createShell(QWidget* parent, const QString& title);
}
