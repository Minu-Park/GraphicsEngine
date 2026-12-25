#include "GraphicsFrameBufferBar.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QSizePolicy>
#include <QVBoxLayout>

#include <algorithm>
#include <array>

namespace
{
constexpr int kBarHeight = 8;
constexpr int kSwatchSize = 8;
constexpr qreal kMinVisibleSegmentWidth = 2.0;

[[nodiscard]] QColor outlineColorFor(const QColor& borderColor, const QColor& fillColor)
{
    if (fillColor.lightness() > 210)
    {
        return borderColor.darker(122);
    }
    return borderColor;
}
} // namespace

class GraphicsFrameBufferBar::TrackWidget final : public QWidget
{
public:
    explicit TrackWidget(const GraphicsFrameBufferBar& owner, QWidget* parent = nullptr)
        : QWidget(parent)
        , m_owner(owner)
    {
        setObjectName(QStringLiteral("GraphicsSettingsBufferBarTrack"));
        setFixedHeight(kBarHeight);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QRectF bounds(rect());
        if (bounds.width() <= 2.0 || bounds.height() <= 2.0)
        {
            return;
        }

        const QRectF outerRect = bounds.adjusted(0.5, 0.5, -0.5, -0.5);
        const qreal radius = outerRect.height() * 0.5;
        QPainterPath capsule;
        capsule.addRoundedRect(outerRect, radius, radius);

        painter.fillPath(capsule, m_owner.m_trackColor);

        struct Segment
        {
            std::uint64_t count = 0;
            QColor color;
            bool isTrack = false;
        };
        const std::array<Segment, 3> parts{{
            {m_owner.m_withDevice.value_or(0U), m_owner.m_cameraColor, false},
            {m_owner.m_inUseByReaders.value_or(0U), m_owner.m_inUseColor, false},
            {m_owner.m_freeBuffers.value_or(0U), m_owner.m_freeColor, m_owner.m_freeColor == m_owner.m_trackColor}
        }};
        const std::array<bool, 3> known{{
            m_owner.m_withDevice.has_value(),
            m_owner.m_inUseByReaders.has_value(),
            m_owner.m_freeBuffers.has_value()
        }};

        std::uint64_t total = 0;
        for (std::size_t i = 0; i < parts.size(); ++i)
        {
            if (known[i])
            {
                total += parts[i].count;
            }
        }

        if (total > 0U)
        {
            const qreal innerLeft = outerRect.left();
            const qreal innerWidth = outerRect.width();
            std::array<qreal, 3> widths{0.0, 0.0, 0.0};
            qreal sumWidths = 0.0;
            for (std::size_t i = 0; i < parts.size(); ++i)
            {
                if (!known[i] || parts[i].count == 0U)
                {
                    continue;
                }
                widths[i] = (std::max)(
                    kMinVisibleSegmentWidth,
                    innerWidth * (static_cast<qreal>(parts[i].count) / static_cast<qreal>(total)));
                sumWidths += widths[i];
            }
            if (sumWidths > innerWidth && sumWidths > 0.0)
            {
                const qreal scale = innerWidth / sumWidths;
                for (qreal& w : widths)
                {
                    w *= scale;
                }
            }

            painter.save();
            painter.setClipPath(capsule);
            qreal cursor = innerLeft;
            for (std::size_t i = 0; i < parts.size(); ++i)
            {
                if (widths[i] <= 0.0)
                {
                    continue;
                }
                const QRectF segmentRect(cursor, outerRect.top(), widths[i], outerRect.height());
                if (!parts[i].isTrack)
                {
                    painter.fillRect(segmentRect, parts[i].color);
                }
                cursor += widths[i];
            }
            painter.restore();
        }

        painter.setPen(QPen(m_owner.m_borderColor, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(capsule);
    }

private:
    const GraphicsFrameBufferBar& m_owner;
};

class GraphicsFrameBufferBar::SwatchWidget final : public QWidget
{
public:
    SwatchWidget(const QColor& fillColor, const QColor& borderColor, const bool outlined, QWidget* parent = nullptr)
        : QWidget(parent)
        , m_fillColor(fillColor)
        , m_borderColor(borderColor)
        , m_outlined(outlined)
    {
        setFixedSize(kSwatchSize, kSwatchSize);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }

    void setColors(const QColor& fillColor, const QColor& borderColor)
    {
        if (m_fillColor == fillColor && m_borderColor == borderColor)
        {
            return;
        }
        m_fillColor = fillColor;
        m_borderColor = borderColor;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF bounds = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setBrush(m_fillColor);
        if (m_outlined)
        {
            painter.setPen(QPen(outlineColorFor(m_borderColor, m_fillColor), 1.0));
        }
        else
        {
            painter.setPen(Qt::NoPen);
        }
        painter.drawRoundedRect(bounds, 2.0, 2.0);
    }

private:
    QColor m_fillColor;
    QColor m_borderColor;
    bool m_outlined = false;
};

GraphicsFrameBufferBar::GraphicsFrameBufferBar(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("GraphicsSettingsBufferBar"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(4);
    rootLayout->setProperty("layoutRole", "stack");

    m_track = new TrackWidget(*this, this);
    rootLayout->addWidget(m_track);

    auto* legendRow = new QWidget(this);
    legendRow->setObjectName(QStringLiteral("GraphicsSettingsBufferLegend"));
    auto* legendLayout = new QHBoxLayout(legendRow);
    legendLayout->setContentsMargins(0, 0, 0, 0);
    legendLayout->setSpacing(8);
    legendLayout->setProperty("layoutRole", "row");

    m_cameraLegend = createLegendPart(QStringLiteral("GraphicsSettingsBufferLegendCamera"), false, legendRow);
    m_inUseLegend = createLegendPart(QStringLiteral("GraphicsSettingsBufferLegendInUse"), false, legendRow);
    m_freeLegend = createLegendPart(QStringLiteral("GraphicsSettingsBufferLegendFree"), true, legendRow);

    legendLayout->addWidget(m_cameraLegend.container, 1);
    legendLayout->addWidget(m_inUseLegend.container, 1);
    legendLayout->addWidget(m_freeLegend.container, 1);
    rootLayout->addWidget(legendRow);

    updateVisuals();
}

GraphicsFrameBufferBar::LegendPart GraphicsFrameBufferBar::createLegendPart(
    const QString& labelObjectName, const bool outlineSwatch, QWidget* parent)
{
    LegendPart part;
    part.container = new QWidget(parent);
    part.container->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto* layout = new QHBoxLayout(part.container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    layout->setProperty("layoutRole", "stack");

    part.swatch = new SwatchWidget(m_trackColor, m_borderColor, outlineSwatch, part.container);
    part.label = new QLabel(part.container);
    part.label->setObjectName(labelObjectName);
    part.label->setProperty("textRole", "caption");
    part.label->setTextFormat(Qt::PlainText);
    part.label->setWordWrap(false);
    part.label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

    layout->addWidget(part.swatch, 0, Qt::AlignVCenter);
    layout->addWidget(part.label, 1, Qt::AlignVCenter);
    return part;
}

void GraphicsFrameBufferBar::setCounts(const std::optional<std::uint64_t> withDevice,
                                       const std::optional<std::uint64_t> inUseByReaders,
                                       const std::optional<std::uint64_t> freeBuffers)
{
    if (m_withDevice == withDevice && m_inUseByReaders == inUseByReaders && m_freeBuffers == freeBuffers)
    {
        return;
    }
    m_withDevice = withDevice;
    m_inUseByReaders = inUseByReaders;
    m_freeBuffers = freeBuffers;
    updateVisuals();
}

bool GraphicsFrameBufferBar::hasKnownParts() const noexcept
{
    return m_withDevice.has_value() || m_inUseByReaders.has_value() || m_freeBuffers.has_value();
}

void GraphicsFrameBufferBar::setTrackColor(const QColor& color)
{
    if (color.isValid() && m_trackColor != color)
    {
        m_trackColor = color;
        updateVisuals();
    }
}

void GraphicsFrameBufferBar::setBorderColor(const QColor& color)
{
    if (color.isValid() && m_borderColor != color)
    {
        m_borderColor = color;
        updateVisuals();
    }
}

void GraphicsFrameBufferBar::setCameraColor(const QColor& color)
{
    if (color.isValid() && m_cameraColor != color)
    {
        m_cameraColor = color;
        updateVisuals();
    }
}

void GraphicsFrameBufferBar::setInUseColor(const QColor& color)
{
    if (color.isValid() && m_inUseColor != color)
    {
        m_inUseColor = color;
        updateVisuals();
    }
}

void GraphicsFrameBufferBar::setFreeColor(const QColor& color)
{
    if (color.isValid() && m_freeColor != color)
    {
        m_freeColor = color;
        updateVisuals();
    }
}

void GraphicsFrameBufferBar::updateVisuals()
{
    m_cameraLegend.swatch->setColors(m_cameraColor, m_borderColor);
    m_inUseLegend.swatch->setColors(m_inUseColor, m_borderColor);
    m_freeLegend.swatch->setColors(m_freeColor, m_borderColor);

    QStringList summaryParts;
    const auto updatePart = [&summaryParts](LegendPart& part, const QString& name,
                                            const std::optional<std::uint64_t> value) {
        const bool visible = value.has_value();
        if (part.container->isVisibleTo(part.container->parentWidget()) != visible)
        {
            part.container->setVisible(visible);
        }
        if (visible)
        {
            const QString text = QStringLiteral("%1 %2").arg(name).arg(*value);
            if (part.label->text() != text)
            {
                part.label->setText(text);
            }
            summaryParts.append(text);
        }
        else if (!part.label->text().isEmpty())
        {
            part.label->clear();
        }
    };

    updatePart(m_cameraLegend, tr("Camera"), m_withDevice);
    updatePart(m_inUseLegend, tr("In use"), m_inUseByReaders);
    updatePart(m_freeLegend, tr("Free"), m_freeBuffers);

    const QString summary = summaryParts.isEmpty()
        ? QString()
        : tr("Buffers: %1").arg(summaryParts.join(QStringLiteral(", ")));
    if (toolTip() != summary)
    {
        setToolTip(summary);
        setAccessibleName(summary);
    }
    m_track->update();
}
