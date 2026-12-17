#include "WorkbenchWindow.h"

#include "WorkbenchAdapter.h"
#include "WorkbenchFixtures.h"
#include "engine/GraphicsViewer.h"

#include <QDockWidget>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

namespace ge::workbench {

WorkbenchWindow::WorkbenchWindow(QWidget* parent)
    : QMainWindow(parent)
{
    setObjectName(QStringLiteral("WorkbenchWindow"));
    setWindowTitle(tr("GraphicsEngine Workbench"));
    resize(1180, 760);

    auto* host = new QWidget(this);
    auto* layout = new QVBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    setCentralWidget(host);
    m_adapter = std::make_unique<WorkbenchAdapter>(host);
    layout->addWidget(m_adapter->viewer());

    auto* dock = new QDockWidget(tr("Synthetic sources"), this);
    dock->setFeatures(QDockWidget::NoDockWidgetFeatures);
    auto* sources = new QListWidget(dock);
    sources->setObjectName(QStringLiteral("WorkbenchSources"));
    sources->setAccessibleName(dock->windowTitle());
    sources->addItems({tr("Image  /  Mono8"), tr("Range  /  Height map")});
    sources->setCurrentRow(0);
    dock->setWidget(sources);
    addDockWidget(Qt::LeftDockWidgetArea, dock);
    resizeDocks({dock}, {190}, Qt::Horizontal);
    connect(sources, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0)
            m_adapter->selectSource(row == 0 ? FixtureKind::Image : FixtureKind::Range);
    });

    auto* tools = addToolBar(tr("Frame controls"));
    tools->setMovable(false);
    const auto command = [this, tools](const char* name, const QString& title, auto invoke) {
        auto* button = new QToolButton(tools);
        button->setObjectName(QString::fromLatin1(name));
        button->setText(title);
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        tools->addWidget(button);
        connect(button, &QToolButton::clicked, this, invoke);
        return button;
    };
    auto* rerun = command("WorkbenchRerun", tr("Reprocess"), [this] { m_adapter->rerun(); });
    rerun->setShortcut(QKeySequence(Qt::Key_F5));
    rerun->setToolTip(tr("Reprocess the selected synthetic source (F5)"));
    tools->addSeparator();
    command("WorkbenchTabs", tr("Tabs"), [this] { m_adapter->setGrid(false); });
    command("WorkbenchGrid", tr("Grid"), [this] { m_adapter->setGrid(true); });
    tools->addSeparator();
    command("WorkbenchRange", tr("Range 2D"), [this] { m_adapter->setRangeSurface(false); });
    command("WorkbenchSurface", tr("Surface 3D"), [this] { m_adapter->setRangeSurface(true); });
    tools->addSeparator();
    command("WorkbenchDetach", tr("Detach"), [this] { m_adapter->detach(); });
    command("WorkbenchRestore", tr("Reattach"), [this] { m_adapter->restore(); });

    auto* status = new QLabel(tr("Preparing synthetic frames..."), this);
    status->setObjectName(QStringLiteral("WorkbenchStatus"));
    status->setTextFormat(Qt::PlainText);
    statusBar()->addWidget(status, 1);
    m_adapter->setStatusCallback([this, sources, status](const QString& message) {
        status->setText(message);
        const QSignalBlocker block(sources);
        sources->setCurrentRow(m_adapter->status().selected == FixtureKind::Range ? 1 : 0);
    });
}

WorkbenchWindow::~WorkbenchWindow()
{
    m_adapter->setStatusCallback({});
}

} // namespace ge::workbench
