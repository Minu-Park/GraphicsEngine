#include "ViewportOverlay.h"

#include <QElapsedTimer>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPalette>
#include <QResizeEvent>
#include <QStyle>
#include <QTimer>

#include <algorithm>

namespace
{
constexpr int kSpinnerSizePx = 14;
constexpr int kHorizontalPaddingPx = 8;
constexpr int kVerticalPaddingPx = 2;
constexpr int kSpinnerGapPx = 6;

/** @brief Inline wait ring; depends only on the widget palette. */
class Spinner final : public QWidget
{
public:
    explicit Spinner(QWidget* parent) : QWidget(parent)
    {
        setFixedSize(kSpinnerSizePx, kSpinnerSizePx);
        m_timer.setInterval(16);
        m_timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&m_timer, &QTimer::timeout, this, [this]
        {
            constexpr qint64 periodMs = 1000;
            m_angle = double(m_clock.elapsed() % periodMs) * 360.0 / double(periodMs);
            update();
        });
        // An idle spinner must not reserve layout space.
        hide();
    }

    void setActive(bool active)
    {
        m_active = active;
        setVisible(active);
        if (active) { m_clock.start(); m_timer.start(); }
        else { m_timer.stop(); }
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (!m_active) return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF arc(1.5, 1.5, 11.0, 11.0);
        painter.setPen(QPen(palette().color(QPalette::Mid), 2.0, Qt::SolidLine, Qt::RoundCap));
        painter.drawArc(arc, 0, 360 * 16);
        painter.setPen(QPen(palette().color(QPalette::Highlight), 2.0,
                            Qt::SolidLine, Qt::RoundCap));
        painter.drawArc(arc, -qRound(m_angle * 16.0), 110 * 16);
    }

private:
    QTimer m_timer;
    QElapsedTimer m_clock;
    double m_angle = 0.0;
    bool m_active = false;
};
}

GraphicsViewportOverlay::GraphicsViewportOverlay(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("EngineViewportOverlay"));
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_StyledBackground, true);
    setFocusPolicy(Qt::NoFocus);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(kHorizontalPaddingPx, kVerticalPaddingPx,
                               kHorizontalPaddingPx, kVerticalPaddingPx);
    layout->setSpacing(kSpinnerGapPx);
    m_spinner = new Spinner(this);
    m_spinner->setObjectName(QStringLiteral("EngineViewportOverlaySpinner"));
    m_text = new QLabel(this);
    m_text->setObjectName(QStringLiteral("EngineViewportOverlayText"));
    m_text->setFrameShape(QFrame::NoFrame);
    m_text->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    layout->addWidget(m_spinner, 0, Qt::AlignVCenter);
    layout->addWidget(m_text, 1, Qt::AlignVCenter);
    static_cast<Spinner*>(m_spinner)->setActive(false);

    hide();
    if (parent != nullptr)
    {
        parent->installEventFilter(this);
    }
}

void GraphicsViewportOverlay::setPointerText(const QString& text)
{
    if (m_pointerText == text) return;
    m_pointerText = text;
    refresh();
}

void GraphicsViewportOverlay::setMessage(const QString& text, const Kind kind, const bool busy)
{
    if (m_message == text && m_kind == kind && m_busy == busy) return;
    m_message = text;
    m_kind = kind;
    m_busy = busy;
    refresh();
}

void GraphicsViewportOverlay::clearMessage()
{
    setMessage(QString(), Kind::Info, false);
}

bool GraphicsViewportOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parent()
        && (event->type() == QEvent::Resize || event->type() == QEvent::Move
            || event->type() == QEvent::Show))
    {
        refresh();
    }
    if (watched == this
        && (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange))
    {
        refresh();
    }
    return QWidget::eventFilter(watched, event);
}

void GraphicsViewportOverlay::refresh()
{
    const QString fullText = m_message.isEmpty() ? m_pointerText : m_message;
    const QString kindName = m_kind == Kind::Error ? QStringLiteral("error")
        : (m_kind == Kind::Warning ? QStringLiteral("warning") : QStringLiteral("info"));
    if (m_text->property("messageKind").toString() != kindName)
    {
        // The label owns the message ink; repolish it so the state applies.
        setProperty("messageKind", kindName);
        m_text->setProperty("messageKind", kindName);
        if (QStyle* s = m_text->style()) { s->unpolish(m_text); s->polish(m_text); }
    }
    static_cast<Spinner*>(m_spinner)->setActive(m_busy && !m_message.isEmpty());
    if (fullText.isEmpty())
    {
        setToolTip(QString());
        setAccessibleName(QString());
        m_text->clear();
        hide();
        return;
    }
    setToolTip(fullText);
    setAccessibleName(fullText);
    // Elide to the space the parent leaves; file names keep their extension.
    // A not-yet-shown host has no settled geometry, so keep the full text.
    QWidget* host = parentWidget();
    if (host != nullptr && host->isVisible())
    {
        int available = host->width() - 2 * kInsetPx - 2 * kHorizontalPaddingPx;
        if (m_spinner->isVisible()) available -= kSpinnerSizePx + kSpinnerGapPx;
        available = std::max(60, available);
        m_text->setText(m_text->fontMetrics().elidedText(fullText, Qt::ElideMiddle, available));
    }
    else
    {
        m_text->setText(fullText);
    }
    adjustSize();
    reanchor();
    if (isHidden()) show();
    raise();
}

void GraphicsViewportOverlay::reanchor()
{
    QWidget* host = parentWidget();
    if (host == nullptr) return;
    const int x = std::max(0, host->width() - width() - kInsetPx);
    const int y = std::max(0, host->height() - height() - kInsetPx);
    if (pos() != QPoint(x, y)) move(x, y);
}
