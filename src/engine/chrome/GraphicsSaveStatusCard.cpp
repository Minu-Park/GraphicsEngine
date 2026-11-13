#include "engine/chrome/GraphicsSaveStatusCard.h"

#include <QEasingCurve>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QResizeEvent>
#include <QShowEvent>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

namespace
{
constexpr int kCardWidth = 322;
constexpr int kAnchorMargin = 16;
constexpr int kResultDismissMs = 4000;
constexpr int kNoticeDismissMs = 4000;

QString saveTitle(const QString& state)
{
    if (state == QStringLiteral("saved")) return GraphicsSaveStatusCard::tr("Data saved");
    if (state == QStringLiteral("failed")) return GraphicsSaveStatusCard::tr("Save failed");
    return GraphicsSaveStatusCard::tr("Saving data…");
}

QString saveGlyph(const QString& state)
{
    if (state == QStringLiteral("saved")) return QStringLiteral(":/Resources/icon/done-48.png");
    if (state == QStringLiteral("failed")) return QStringLiteral(":/Resources/icon/error-48.png");
    return QStringLiteral(":/Resources/icon/save-48.png");
}
}

/** @brief Keeps a long path or file name inside the card and exposes it in the tooltip. */
class GraphicsSaveStatusCard::ElidedLabel final : public QLabel
{
public:
    explicit ElidedLabel(QWidget* parent = nullptr) : QLabel(parent)
    {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }

    void setFullText(const QString& text)
    {
        _fullText = text;
        setToolTip(text);
        updateText();
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QLabel::resizeEvent(event);
        updateText();
    }

private:
    void updateText()
    {
        QLabel::setText(fontMetrics().elidedText(_fullText, Qt::ElideMiddle, qMax(0, width())));
    }

    QString _fullText;
};

GraphicsSaveStatusCard::GraphicsSaveStatusCard(QWidget* anchor)
    : QFrame(anchor)
    , m_anchor(anchor)
{
    // Reuse the shared loading-card surface; the card is a viewport overlay, not
    // a separate window, so the engine never blocks on it.
    setObjectName(QStringLiteral("LoadingFrame"));
    setAttribute(Qt::WA_StyledBackground, true);
    setProperty("saveStatusCard", true);
    setFixedWidth(kCardWidth);
    setFocusPolicy(Qt::NoFocus);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(6);

    auto* header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(8);
    m_glyph = new QLabel(this);
    m_glyph->setObjectName(QStringLiteral("SaveStatusGlyph"));
    m_glyph->setProperty("inlineGlyphSize", 16);
    m_glyph->setProperty("textRole", "body");
    m_glyph->setFixedSize(16, 16);
    header->addWidget(m_glyph, 0, Qt::AlignVCenter);
    m_title = new QLabel(this);
    m_title->setObjectName(QStringLiteral("SaveStatusTitle"));
    m_title->setProperty("textRole", "sectionTitle");
    header->addWidget(m_title, 1);
    layout->addLayout(header);

    m_directory = new ElidedLabel(this);
    m_directory->setObjectName(QStringLiteral("SaveStatusDirectory"));
    m_directory->setProperty("textRole", "caption");
    m_directory->setMinimumHeight(0);
    layout->addWidget(m_directory);

    m_fileName = new ElidedLabel(this);
    m_fileName->setObjectName(QStringLiteral("SaveStatusFile"));
    m_fileName->setProperty("textRole", "body");
    m_fileName->setMinimumHeight(0);
    layout->addWidget(m_fileName);

    m_notice = new QLabel(this);
    m_notice->setObjectName(QStringLiteral("SaveStatusNotice"));
    m_notice->setProperty("textRole", "description");
    m_notice->setMinimumHeight(0);
    m_notice->setWordWrap(true);
    m_notice->hide();
    layout->addWidget(m_notice);

    m_detail = new QLabel(this);
    m_detail->setObjectName(QStringLiteral("SaveStatusDetail"));
    m_detail->setMinimumHeight(0);
    m_detail->setWordWrap(true);
    m_detail->hide();
    layout->addWidget(m_detail);

    m_progress = new QFrame(this);
    m_progress->setObjectName(QStringLiteral("GraphicsSaveStatusProgress"));
    m_progress->setFixedHeight(8);
    m_progress->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_progress->hide();
    // The engine owns this module and cannot use the host's Chrome progress
    // widget, so the card animates its own fill instead of showing a full bar.
    m_progressFill = new QFrame(m_progress);
    m_progressFill->setObjectName(QStringLiteral("GraphicsSaveStatusProgressFill"));
    m_progressFill->setAttribute(Qt::WA_StyledBackground, true);
    m_progressFill->setFixedHeight(8);
    m_progressFill->move(0, 0);
    m_progressAnimation = new QPropertyAnimation(m_progressFill, "pos", this);
    m_progressAnimation->setDuration(1100);
    m_progressAnimation->setLoopCount(-1);
    m_progressAnimation->setEasingCurve(QEasingCurve::InOutSine);
    layout->addWidget(m_progress);

    m_dismissButton = new QPushButton(tr("Dismiss"), this);
    m_dismissButton->setObjectName(QStringLiteral("SaveStatusDismiss"));
    m_dismissButton->hide();
    connect(m_dismissButton, &QPushButton::clicked, this, &GraphicsSaveStatusCard::dismiss);
    auto* footer = new QHBoxLayout;
    footer->setContentsMargins(0, 2, 0, 0);
    footer->addStretch(1);
    footer->addWidget(m_dismissButton);
    layout->addLayout(footer);

    m_noticeTimer = new QTimer(this);
    m_noticeTimer->setSingleShot(true);
    connect(m_noticeTimer, &QTimer::timeout, this, [this]()
    {
        m_notice->hide();
        if (m_state == QStringLiteral("refused")) setState(QStringLiteral("saving"));
        adjustSize();
        reposition();
    });

    m_dismissTimer = new QTimer(this);
    m_dismissTimer->setSingleShot(true);
    m_dismissTimer->setInterval(kResultDismissMs);
    connect(m_dismissTimer, &QTimer::timeout, this, &GraphicsSaveStatusCard::dismiss);

    hide();
    if (m_anchor) m_anchor->installEventFilter(this);
}

void GraphicsSaveStatusCard::showSaving(const QString& filePath)
{
    m_noticeTimer->stop();
    m_dismissTimer->stop();
    m_notice->hide();
    m_dismissButton->hide();
    m_detail->hide();
    m_detail->clear();
    m_progress->show();
    setState(QStringLiteral("saving"));
    m_title->setText(saveTitle(m_state));
    setGlyph(saveGlyph(m_state));
    setPath(filePath);
    show();
    adjustSize();
    startProgressAnimation();
    reposition();
    raise();
}

void GraphicsSaveStatusCard::showRefusal()
{
    if (m_state.isEmpty()) showSaving({});
    m_dismissTimer->stop();
    m_notice->setText(tr("Another save is already running."));
    m_notice->show();
    m_noticeTimer->start(kNoticeDismissMs);
    setState(QStringLiteral("refused"));
    m_title->setText(saveTitle(m_state));
    setGlyph(saveGlyph(m_state));
    m_progress->show();
    show();
    adjustSize();
    startProgressAnimation();
    reposition();
    raise();
}

void GraphicsSaveStatusCard::showSaved(const QString& filePath, const QString& summary)
{
    m_noticeTimer->stop();
    m_notice->hide();
    m_progress->hide();
    stopProgressAnimation();
    m_dismissButton->hide();
    setState(QStringLiteral("saved"));
    m_title->setText(saveTitle(m_state));
    setGlyph(saveGlyph(m_state));
    setPath(filePath);
    setDetailRole(QStringLiteral("caption"));
    m_detail->setText(summary);
    m_detail->setVisible(!summary.isEmpty());
    show();
    adjustSize();
    reposition();
    raise();
    m_dismissTimer->start();
}

void GraphicsSaveStatusCard::showFailed(const QString& filePath, const QString& error)
{
    m_noticeTimer->stop();
    m_dismissTimer->stop();
    m_notice->hide();
    m_progress->hide();
    stopProgressAnimation();
    setState(QStringLiteral("failed"));
    m_title->setText(saveTitle(m_state));
    setGlyph(saveGlyph(m_state));
    setPath(filePath);
    const QString preserved = tr("The existing file was not changed.");
    const QString detail = error.trimmed();
    setDetailRole(QStringLiteral("error"));
    QString text = detail;
    if (!text.isEmpty() && !text.endsWith(QLatin1Char('.')))
    {
        text += QLatin1Char('.');
    }
    m_detail->setText(text.isEmpty() ? preserved : text + QLatin1Char(' ') + preserved);
    m_detail->show();
    m_dismissButton->show();
    show();
    adjustSize();
    reposition();
    raise();
}

void GraphicsSaveStatusCard::dismiss()
{
    m_noticeTimer->stop();
    m_dismissTimer->stop();
    m_notice->hide();
    stopProgressAnimation();
    setState({});
    hide();
}

QString GraphicsSaveStatusCard::stateName() const
{
    return m_state;
}

bool GraphicsSaveStatusCard::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_anchor && event->type() == QEvent::Resize) reposition();
    return QFrame::eventFilter(watched, event);
}

void GraphicsSaveStatusCard::showEvent(QShowEvent* event)
{
    QFrame::showEvent(event);
    reposition();
}

void GraphicsSaveStatusCard::setState(const QString& state)
{
    m_state = state;
    setProperty("saveStatusState", state);
    style()->unpolish(this);
    style()->polish(this);
    update();
}

void GraphicsSaveStatusCard::setGlyph(const QString& resourcePath)
{
    m_glyph->setProperty("inlineGlyph", resourcePath);
    m_glyph->style()->unpolish(m_glyph);
    m_glyph->style()->polish(m_glyph);
}

void GraphicsSaveStatusCard::setDetailRole(const QString& role)
{
    m_detail->setProperty("textRole", role);
    m_detail->style()->unpolish(m_detail);
    m_detail->style()->polish(m_detail);
}

void GraphicsSaveStatusCard::setPath(const QString& filePath)
{
    const QFileInfo info(filePath);
    const QString directory = info.path();
    const QString fileName = info.fileName();
    m_directory->setFullText(directory);
    m_fileName->setFullText(fileName);
    m_directory->setVisible(!directory.isEmpty());
    m_fileName->setVisible(!fileName.isEmpty());
    m_directory->setToolTip(filePath);
    m_fileName->setToolTip(filePath);
}

void GraphicsSaveStatusCard::reposition()
{
    if (!m_anchor) return;
    move(qMax(kAnchorMargin, m_anchor->width() - width() - kAnchorMargin), kAnchorMargin);
    raise();
}

void GraphicsSaveStatusCard::startProgressAnimation()
{
    const int trackWidth = m_progress->width();
    if (trackWidth <= 0)
    {
        m_progressAnimation->stop();
        return;
    }
    const int fillWidth = qMax(48, trackWidth / 3);
    m_progressFill->resize(fillWidth, qMax(1, m_progress->height()));
    m_progressAnimation->stop();
    m_progressAnimation->setStartValue(QPoint(0, 0));
    m_progressAnimation->setEndValue(QPoint(qMax(0, trackWidth - fillWidth), 0));
    m_progressAnimation->start();
}

void GraphicsSaveStatusCard::stopProgressAnimation()
{
    m_progressAnimation->stop();
    m_progressFill->move(0, 0);
}
