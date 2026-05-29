#include "AnalysisDialogManager.h"

#include "graphics/plot/PlotViewWidget.h"
#include "graphics/plot/StatisticsTableWidget.h"

#include <QDialog>
#include <QVBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QIcon>
#include <QBitmap>
#include <QPainter>
#include <QPainterPath>
#include <QGuiApplication>
#include <QScreen>
#include <QCursor>

#include <algorithm>

namespace {

class AnalysisDialogTitleBar final : public QWidget
{
public:
    explicit AnalysisDialogTitleBar(QDialog* parentDialog, const QString& title)
        : QWidget(parentDialog)
        , m_parentDialog(parentDialog)
    {
        setObjectName(QStringLiteral("AnalysisDialogTitleBar"));
        setFixedHeight(30);

        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(12, 0, 12, 0);
        layout->setSpacing(6);

        auto* titleLabel = new QLabel(title, this);
        titleLabel->setObjectName(QStringLiteral("AnalysisDialogTitleLabel"));
        titleLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
        layout->addWidget(titleLabel, 0, Qt::AlignVCenter);

        layout->addStretch();

        auto* closeButton = new QPushButton(this);
        closeButton->setObjectName(QStringLiteral("AnalysisDialogCloseButton"));
        closeButton->setFocusPolicy(Qt::NoFocus);
        closeButton->setFixedSize(20, 20);

        QIcon closeIcon(QStringLiteral(":/Resources/Icons/icons8-close-window-48.png"));
        if (!closeIcon.isNull())
        {
            closeButton->setIcon(closeIcon);
            closeButton->setIconSize(QSize(16, 16));
        }
        else
        {
            closeButton->setText(QString::fromUtf8("\u00D7"));
        }
        layout->addWidget(closeButton, 0, Qt::AlignVCenter);

        connect(closeButton, &QPushButton::clicked, m_parentDialog, &QDialog::close);
        closeButton->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        auto* closeButton = findChild<QPushButton*>(QStringLiteral("AnalysisDialogCloseButton"));
        if (closeButton && watched == closeButton)
        {
            if (event->type() == QEvent::Enter)
            {
                QIcon hoverIcon(QStringLiteral(":/Resources/Icons/icons8-close-window-48-hover.png"));
                if (!hoverIcon.isNull())
                {
                    closeButton->setIcon(hoverIcon);
                }
            }
            else if (event->type() == QEvent::Leave)
            {
                QIcon normalIcon(QStringLiteral(":/Resources/Icons/icons8-close-window-48.png"));
                if (!normalIcon.isNull())
                {
                    closeButton->setIcon(normalIcon);
                }
            }
        }
        return QWidget::eventFilter(watched, event);
    }

    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(255, 255, 255));

        QPainterPath path;
        path.setFillRule(Qt::WindingFill);
        qreal r = 11.0; // 1px border margin concentric offset (12px parent border - 1px margin)
        path.addRoundedRect(rect(), r, r);
        path.addRect(0, r, width(), height() - r);
        painter.drawPath(path.simplified());

        // Draw bottom border separator line
        painter.setPen(QPen(QColor(0xd9, 0xe1, 0xea), 1));
        painter.drawLine(0, height() - 1, width(), height() - 1);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton)
        {
            m_dragPosition = event->globalPosition().toPoint() - m_parentDialog->frameGeometry().topLeft();
            m_isDragging = true;
            event->accept();
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (m_isDragging && (event->buttons() & Qt::LeftButton))
        {
            m_parentDialog->move(event->globalPosition().toPoint() - m_dragPosition);
            event->accept();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton)
        {
            m_isDragging = false;
            event->accept();
        }
    }

private:
    QDialog* m_parentDialog = nullptr;
    QPoint m_dragPosition;
    bool m_isDragging = false;
};

class AnalysisDialog final : public QDialog
{
public:
    explicit AnalysisDialog(QWidget* parent = nullptr)
        : QDialog(parent)
    {
        setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
        setAttribute(Qt::WA_DeleteOnClose, true);
        setAttribute(Qt::WA_TranslucentBackground, true);
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        // Draw smooth rounded white background with light border #d9e1ea
        painter.setPen(QPen(QColor(0xd9, 0xe1, 0xea), 1));
        painter.setBrush(QBrush(Qt::white));

        QRectF r = rect();
        r.adjust(0.5, 0.5, -0.5, -0.5); // Align to grid boundary for crisp rendering
        painter.drawRoundedRect(r, 12, 12);
    }
};

void positionDialogNearCursor(QDialog* dialog)
{
    dialog->adjustSize();
    QPoint targetPos = QCursor::pos() + QPoint(15, 5);
    QScreen* screen = QGuiApplication::screenAt(targetPos);
    if (!screen)
    {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen)
    {
        QRect screenGeom = screen->availableGeometry();
        if (targetPos.x() + dialog->width() > screenGeom.right())
        {
            targetPos.setX(screenGeom.right() - dialog->width());
        }
        if (targetPos.x() < screenGeom.left())
        {
            targetPos.setX(screenGeom.left());
        }
        if (targetPos.y() + dialog->height() > screenGeom.bottom())
        {
            targetPos.setY(screenGeom.bottom() - dialog->height());
        }
        if (targetPos.y() < screenGeom.top())
        {
            targetPos.setY(screenGeom.top());
        }
    }
    dialog->move(targetPos);
}

} // namespace

AnalysisDialogManager::AnalysisDialogManager(QWidget* dialogParent, QObject* parent)
    : QObject(parent)
    , m_dialogParent(dialogParent)
{
}

void AnalysisDialogManager::show(const AnalysisData& data)
{
    if (data.mode == AnalysisMode::Statistics)
    {
        showStatisticsData(data);
    }
    else if (data.mode == AnalysisMode::LineProfile)
    {
        showLineProfileData(data);
    }
    else
    {
        showPlotData(data);
    }
}

void AnalysisDialogManager::closeAll()
{
    if (!m_lineProfileDialog.isNull())
    {
        m_lineProfileDialog->close();
    }
    for (const QPointer<QDialog>& dialog : m_plotDialogs)
    {
        if (!dialog.isNull())
        {
            dialog->close();
        }
    }
    m_plotDialogs.clear();
    for (const QPointer<QDialog>& dialog : m_statisticsDialogs)
    {
        if (!dialog.isNull())
        {
            dialog->close();
        }
    }
    m_statisticsDialogs.clear();
}

void AnalysisDialogManager::showPlotData(const AnalysisData& data)
{
    auto* dialog = new AnalysisDialog(m_dialogParent);
    dialog->setObjectName(QStringLiteral("AnalysisDialog"));
    dialog->setWindowTitle(data.title.isEmpty() ? tr("Plot View") : data.title);

    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(1, 1, 1, 1);
    layout->setSpacing(0);

    const QString title = data.title.isEmpty() ? tr("Plot View") : data.title;
    auto* titleBar = new AnalysisDialogTitleBar(dialog, title);
    layout->addWidget(titleBar);

    auto* plot = new PlotViewWidget(dialog);
    plot->setAnalysisData(data);
    layout->addWidget(plot);

    m_plotDialogs.push_back(dialog);
    connect(dialog, &QObject::destroyed, this, [this, dialog]()
    {
        m_plotDialogs.erase(
            std::remove_if(m_plotDialogs.begin(), m_plotDialogs.end(), [dialog](const QPointer<QDialog>& candidate)
            {
                return candidate.isNull() || candidate == dialog;
            }),
            m_plotDialogs.end());
    });

    positionDialogNearCursor(dialog);
    dialog->show();
}

void AnalysisDialogManager::showLineProfileData(const AnalysisData& data)
{
    if (m_lineProfileDialog.isNull() || m_lineProfilePlot.isNull())
    {
        auto* dialog = new AnalysisDialog(m_dialogParent);
        dialog->setObjectName(QStringLiteral("AnalysisDialog"));
        dialog->setWindowTitle(data.title.isEmpty() ? tr("Line Profile") : data.title);

        auto* layout = new QVBoxLayout(dialog);
        layout->setContentsMargins(1, 1, 1, 1);
        layout->setSpacing(0);

        const QString title = data.title.isEmpty() ? tr("Line Profile") : data.title;
        auto* titleBar = new AnalysisDialogTitleBar(dialog, title);
        layout->addWidget(titleBar);

        auto* plot = new PlotViewWidget(dialog);
        layout->addWidget(plot);

        connect(plot, &PlotViewWidget::lineProfileLineEdited, this, &AnalysisDialogManager::lineProfileLineEdited);
        connect(dialog, &QObject::destroyed, this, [this]()
        {
            m_lineProfileDialog = nullptr;
            m_lineProfilePlot = nullptr;
        });

        m_lineProfileDialog = dialog;
        m_lineProfilePlot = plot;
        plot->setAnalysisData(data);
        positionDialogNearCursor(dialog);
        dialog->show();
        return;
    }

    m_lineProfileDialog->setWindowTitle(data.title.isEmpty() ? tr("Line Profile") : data.title);
    m_lineProfilePlot->setAnalysisData(data);
    m_lineProfileDialog->show();
    m_lineProfileDialog->raise();
}

void AnalysisDialogManager::showStatisticsData(const AnalysisData& data)
{
    auto* dialog = new AnalysisDialog(m_dialogParent);
    dialog->setObjectName(QStringLiteral("AnalysisDialog"));
    dialog->setWindowTitle(data.title.isEmpty() ? tr("Statistics") : data.title);
    dialog->resize(560, 220);

    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(1, 1, 1, 1);
    layout->setSpacing(0);

    const QString title = data.title.isEmpty() ? tr("Statistics") : data.title;
    auto* titleBar = new AnalysisDialogTitleBar(dialog, title);
    layout->addWidget(titleBar);

    auto* statistics = new StatisticsTableWidget(dialog);
    statistics->setAnalysisData(data);
    layout->addWidget(statistics);

    m_statisticsDialogs.push_back(dialog);
    connect(dialog, &QObject::destroyed, this, [this, dialog]()
    {
        m_statisticsDialogs.erase(
            std::remove_if(m_statisticsDialogs.begin(), m_statisticsDialogs.end(), [dialog](const QPointer<QDialog>& candidate)
            {
                return candidate.isNull() || candidate == dialog;
            }),
            m_statisticsDialogs.end());
    });

    positionDialogNearCursor(dialog);
    dialog->show();
}
