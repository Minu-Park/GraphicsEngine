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

#include <cstdint>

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
    if (auto* viewer = m_adapter->viewer())
        layout->addWidget(viewer);

    auto* dock = new QDockWidget(tr("Synthetic sources"), this);
    dock->setFeatures(QDockWidget::NoDockWidgetFeatures);
    auto* panel = new QWidget(dock);
    auto* column = new QVBoxLayout(panel);
    auto* sources = new QListWidget(panel);
    sources->setObjectName(QStringLiteral("WorkbenchSources"));
    sources->setAccessibleName(dock->windowTitle());
    sources->addItems({tr("Image  /  Mono8"), tr("Range  /  Height map")});
    sources->setCurrentRow(0);
    column->addWidget(sources);
    auto* analysis = new QLabel(panel);
    analysis->setObjectName(QStringLiteral("WorkbenchAnalysis"));
    analysis->setAccessibleName(tr("Image statistics"));
    analysis->setTextFormat(Qt::PlainText);
    analysis->setWordWrap(true);
    analysis->setTextInteractionFlags(Qt::TextSelectableByMouse);
    column->addWidget(analysis);
    dock->setWidget(panel);
    addDockWidget(Qt::LeftDockWidgetArea, dock);
    resizeDocks({dock}, {218}, Qt::Horizontal);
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
    command("WorkbenchNextFrame", tr("Next frame"), [this, sequence = std::uint64_t{}]() mutable {
        m_adapter->requestSyntheticFrame(m_adapter->status().selected, ++sequence);
    });
    auto* rerun = command("WorkbenchRerun", tr("Reprocess"), [this] { m_adapter->rerun(); });
    rerun->setShortcut(QKeySequence(Qt::Key_F5));
    rerun->setToolTip(tr("Reprocess the selected synthetic source (F5)"));
    auto* composite = command("WorkbenchComposite", tr("Composite"), [this] { m_adapter->composite(); });
    tools->addSeparator();
    command("WorkbenchTabs", tr("Tabs"), [this] { m_adapter->setGrid(false); });
    command("WorkbenchGrid", tr("Grid"), [this] { m_adapter->setGrid(true); });
    tools->addSeparator();
    command("WorkbenchRange", tr("Range 2D"), [this] { m_adapter->setRangeSurface(false); });
    command("WorkbenchSurface", tr("Surface 3D"), [this] { m_adapter->setRangeSurface(true); });
    tools->addSeparator();
    auto* detach = command("WorkbenchDetach", tr("Detach"), [this] { m_adapter->detach(); });
    auto* restore = command("WorkbenchRestore", tr("Reattach"), [this] { m_adapter->restore(); });

    auto* status = new QLabel(tr("Preparing synthetic frames..."), this);
    status->setObjectName(QStringLiteral("WorkbenchStatus"));
    status->setTextFormat(Qt::PlainText);
    statusBar()->addWidget(status, 1);
    m_adapter->setStatusCallback([this, sources, status, analysis, composite, detach, restore](const QString& message) {
        const auto state = m_adapter->status();
        const bool image = state.selected == FixtureKind::Image;
        status->setText(message);
        analysis->setText(state.analysis);
        analysis->setVisible(image && !state.analysis.isEmpty());
        composite->setEnabled(image && !state.pending);
        detach->setEnabled(!state.hasDetachedView);
        restore->setEnabled(state.hasDetachedView);
        const QSignalBlocker block(sources);
        sources->setCurrentRow(image ? 0 : 1);
    });
}

WorkbenchWindow::~WorkbenchWindow()
{
    m_adapter->setStatusCallback({});
}

} // namespace ge::workbench
