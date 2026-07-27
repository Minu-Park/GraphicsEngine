#include "AnalysisPanelManager.h"

#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"

#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QSizePolicy>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

AnalysisPanelManager::AnalysisPanelManager(QWidget* panelParent, QObject* parent)
    : QObject(parent)
    , m_panel(new QWidget(panelParent))
    , m_tabs(new QTabWidget(m_panel))
    , m_fitButton(new QToolButton(m_panel))
{
    m_panel->setObjectName(QStringLiteral("AnalysisPanel"));
    m_panel->setMinimumHeight(120);
    m_panel->setVisible(false);

    auto* rootLayout = new QVBoxLayout(m_panel);
    rootLayout->setObjectName(QStringLiteral("AnalysisPanelRootLayout"));

    auto* header = new QWidget(m_panel);
    header->setObjectName(QStringLiteral("AnalysisPanelHeader"));
    header->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setObjectName(QStringLiteral("AnalysisPanelHeaderLayout"));

    auto* title = new QLabel(tr("Analysis"), header);
    title->setObjectName(QStringLiteral("AnalysisPanelTitle"));
    headerLayout->addWidget(title);
    headerLayout->addStretch();

    m_fitButton->setObjectName(QStringLiteral("AnalysisPanelFitButton"));
    m_fitButton->setText(tr("Fit"));
    m_fitButton->setToolTip(tr("Reset plot range"));
    m_fitButton->setEnabled(false);
    headerLayout->addWidget(m_fitButton);

    auto* closeButton = new QToolButton(header);
    closeButton->setObjectName(QStringLiteral("AnalysisPanelCloseButton"));
    closeButton->setIcon(QIcon(QStringLiteral(":/Resources/Icons/icons8-close-window-48.png")));
    closeButton->setToolTip(tr("Hide analysis"));
    headerLayout->addWidget(closeButton);

    rootLayout->addWidget(header);
    m_tabs->setObjectName(QStringLiteral("AnalysisPanelTabs"));
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    rootLayout->addWidget(m_tabs);

    connect(m_tabs, &QTabWidget::tabCloseRequested, this, [this](const int index)
    {
        QWidget* const tab = m_tabs->widget(index);
        if (tab == nullptr)
        {
            return;
        }

        if (tab == m_lineProfileUpdateTarget)
        {
            m_lineProfileUpdateTarget = nullptr;
        }
        m_tabs->removeTab(index);
        delete tab;
        if (m_tabs->count() == 0 && m_hasAnalysis)
        {
            m_hasAnalysis = false;
            m_requestedVisible = false;
            applyVisibility();
            emit hasAnalysisChanged(false);
        }
    });
    connect(closeButton, &QToolButton::clicked, this, [this]() { setPanelVisible(false); });
    connect(m_fitButton, &QToolButton::clicked, this, &AnalysisPanelManager::resetActivePlotView);
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](const int)
    {
        m_fitButton->setEnabled(qobject_cast<PlotViewWidget*>(m_tabs->currentWidget()) != nullptr);
    });
}

QWidget* AnalysisPanelManager::widget() const noexcept
{
    return m_panel;
}

bool AnalysisPanelManager::isPanelVisible() const noexcept
{
    return m_panel->isVisible();
}

void AnalysisPanelManager::show(const AnalysisData& data)
{
    if (data.mode == AnalysisMode::LineProfile && !m_lineProfileUpdateTarget.isNull())
    {
        m_lineProfileUpdateTarget->setAnalysisData(data);
        m_tabs->setCurrentWidget(m_lineProfileUpdateTarget);
        m_lineProfileUpdateTarget = nullptr;
    }
    else if (data.mode == AnalysisMode::Statistics)
    {
        addStatisticsTab(data);
    }
    else
    {
        addPlotTab(data);
    }

    if (!m_hasAnalysis)
    {
        m_hasAnalysis = true;
        emit hasAnalysisChanged(true);
    }
    m_requestedVisible = true;
    applyVisibility();
}

void AnalysisPanelManager::setPanelVisible(const bool visible)
{
    if (visible && !m_hasAnalysis)
    {
        return;
    }
    m_requestedVisible = visible;
    applyVisibility();
}

void AnalysisPanelManager::setVisibilitySuppressed(const bool suppressed)
{
    if (m_visibilitySuppressed == suppressed)
    {
        return;
    }

    m_visibilitySuppressed = suppressed;
    applyVisibility();
}

void AnalysisPanelManager::closeAll()
{
    m_requestedVisible = false;
    applyVisibility();
    if (!m_hasAnalysis)
    {
        return;
    }

    m_lineProfileUpdateTarget = nullptr;
    while (m_tabs->count() > 0)
    {
        QWidget* const tab = m_tabs->widget(0);
        m_tabs->removeTab(0);
        delete tab;
    }
    m_hasAnalysis = false;
    emit hasAnalysisChanged(false);
}

void AnalysisPanelManager::applyVisibility()
{
    const bool visible = m_requestedVisible && !m_visibilitySuppressed;
    if (m_panel->isVisible() == visible)
    {
        return;
    }

    m_panel->setVisible(visible);
    emit visibilityChanged(visible);
}

QString AnalysisPanelManager::uniqueTabTitle(const QString& baseTitle) const
{
    const QString title = baseTitle.isEmpty() ? tr("Analysis") : baseTitle;
    const auto hasTitle = [this](const QString& candidate)
    {
        for (int index = 0; index < m_tabs->count(); ++index)
        {
            if (m_tabs->tabText(index) == candidate)
            {
                return true;
            }
        }
        return false;
    };

    if (!hasTitle(title))
    {
        return title;
    }

    for (int suffix = 2;; ++suffix)
    {
        const QString candidate = QStringLiteral("%1 (%2)").arg(title).arg(suffix);
        if (!hasTitle(candidate))
        {
            return candidate;
        }
    }
}

void AnalysisPanelManager::addPlotTab(const AnalysisData& data)
{
    auto* plot = new PlotViewWidget(m_tabs);
    plot->setAnalysisData(data);
    const int index = m_tabs->addTab(plot, uniqueTabTitle(data.title));
    m_tabs->setCurrentIndex(index);

    if (data.mode == AnalysisMode::LineProfile)
    {
        connect(plot, &PlotViewWidget::lineProfileLineEdited, this, [this, plot](const QLine line)
        {
            m_lineProfileUpdateTarget = plot;
            emit lineProfileLineEdited(line);
        });
    }
}

void AnalysisPanelManager::addStatisticsTab(const AnalysisData& data)
{
    auto* statistics = new StatisticsTableWidget(m_tabs);
    statistics->setAnalysisData(data);
    const int index = m_tabs->addTab(statistics, uniqueTabTitle(data.title));
    m_tabs->setCurrentIndex(index);
}

void AnalysisPanelManager::resetActivePlotView()
{
    if (auto* plot = qobject_cast<PlotViewWidget*>(m_tabs->currentWidget()))
    {
        plot->resetView();
    }
}
