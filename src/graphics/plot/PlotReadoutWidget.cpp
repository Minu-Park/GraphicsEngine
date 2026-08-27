#include "PlotReadoutWidget.h"

#include <QLabel>
#include <QSizePolicy>
#include <QVBoxLayout>

PlotReadoutWidget::PlotReadoutWidget(QWidget* parent)
    : QFrame(parent)
    , m_label(new QLabel(this))
{
    setObjectName(QStringLiteral("PlotViewReadout"));
    setFrameShape(QFrame::NoFrame);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);

    m_label->setObjectName(QStringLiteral("PlotViewReadoutText"));
    m_label->setTextFormat(Qt::PlainText);
    m_label->setWordWrap(true);
    m_label->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_label);
    hide();
}

void PlotReadoutWidget::setLines(const QStringList& lines)
{
    m_lines = lines;
    m_label->setText(m_lines.join(QLatin1Char('\n')));
    setVisible(!m_lines.isEmpty());
    adjustSize();
}

void PlotReadoutWidget::clearReadout()
{
    setLines({});
}

bool PlotReadoutWidget::hasContent() const noexcept
{
    return !m_lines.isEmpty();
}

QStringList PlotReadoutWidget::lines() const
{
    return m_lines;
}
