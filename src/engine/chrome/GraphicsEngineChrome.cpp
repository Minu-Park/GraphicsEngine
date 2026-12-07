#include "GraphicsEngineChrome.h"

#include "engine/color/ColorLayerCatalog.h"

#include <QAction>
#include <QActionGroup>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QIcon>
#include <QLabel>
#include <QMenu>
#include <QtMath>
#include <QPainter>
#include <QPalette>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QSize>
#include <QSizePolicy>
#include <QStyle>
#include <QStylePainter>
#include <QStatusBar>
#include <QTimer>
#include <QToolButton>
#include <QToolBar>
#include <QWheelEvent>
#include <QVariant>
#include <QWidgetAction>
#include <QWidget>
#include <QHBoxLayout>

#include <algorithm>

/** @brief GE-local wait indicator; it depends only on Qt and the widget palette. */
class GraphicsSaveWaitSpinner final : public QWidget
{
public:
    explicit GraphicsSaveWaitSpinner(QWidget* parent = nullptr) : QWidget(parent)
    {
        setFixedSize(16, 16);
        _timer.setParent(this);
        _timer.setTimerType(Qt::PreciseTimer);
        _timer.setInterval(16);
        connect(&_timer, &QTimer::timeout, this, [this] {
            constexpr qint64 periodMs = 1000;
            _angle = double(_clock.elapsed() % periodMs) * 360.0 / double(periodMs);
            update();
        });
    }

    void setActive(const bool active)
    {
        if (_active == active)
        {
            syncAnimation();
            return;
        }
        _active = active;
        syncAnimation();
    }

protected:
    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::Show || event->type() == QEvent::ShowToParent)
        {
            syncAnimation();
        }
        else if (event->type() == QEvent::Hide || event->type() == QEvent::HideToParent)
        {
            _timer.stop();
            update();
        }
        else if (event->type() == QEvent::StyleChange)
        {
            syncAnimation();
        }
        return QWidget::event(event);
    }

    void paintEvent(QPaintEvent*) override
    {
        if (!_active) return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF arc(QPointF(2.0, 2.0), QSizeF(12.0, 12.0));
        painter.setPen(QPen(palette().color(QPalette::Mid), 2.0, Qt::SolidLine, Qt::RoundCap));
        painter.drawArc(arc, 0, 360 * 16);
        painter.setPen(QPen(palette().color(QPalette::Highlight), 2.0,
                            Qt::SolidLine, Qt::RoundCap));
        painter.drawArc(arc, -qRound(_angle * 16.0), 110 * 16);
    }

private:
    void syncAnimation()
    {
        const bool animationsEnabled = style()->styleHint(
            QStyle::SH_Widget_Animation_Duration, nullptr, this) > 0;
        if (_active && !isHidden() && animationsEnabled)
        {
            if (!_timer.isActive())
            {
                _clock.start();
                _timer.start();
            }
        }
        else
        {
            _timer.stop();
            if (!_active || !animationsEnabled) _angle = 0.0;
        }
        update();
    }

    QTimer _timer;
    QElapsedTimer _clock;
    double _angle = 0.0;
    bool _active = false;
};

/** @brief Paints pointer telemetry without changing the label's layout text. */
class GraphicsPointerStatusLabel final : public QLabel
{
public:
    using QLabel::QLabel;

    bool setReadout(const QString& text)
    {
        if (toolTip() == text) return false;
        const bool presenceChanged = toolTip().isEmpty() != text.isEmpty();
        setToolTip(text);
        setAccessibleName(text);
        update();
        return presenceChanged;
    }

    void setDisplayMode(GraphicsDisplayMode mode)
    {
        if (m_mode == mode) return;
        m_mode = mode;
        updateGeometry();
    }

    int minimumReadoutWidth() const
    {
        const bool pointReadout = m_mode == GraphicsDisplayMode::Surface3D
            || m_mode == GraphicsDisplayMode::PointCloud3D;
        const char* sample = pointReadout ? "Point 888888  X -88.888…" : "X8888 Y8888…";
        const QMargins padding = contentsMargins();
        return fontMetrics().horizontalAdvance(QCoreApplication::translate("GraphicsEngineChrome", sample))
            + padding.left() + padding.right();
    }

    QSize sizeHint() const override
    {
        // Measure the longest standard fields together, including Bayer's raw
        // code plus displayed RGB, and the exponent form of physical range values.
        const QFontMetrics metrics = fontMetrics();
        const auto widthOf = [&metrics](const char* sample) {
            return metrics.horizontalAdvance(QCoreApplication::translate("GraphicsEngineChrome", sample));
        };
        int textWidth = 0;
        switch (m_mode)
        {
        case GraphicsDisplayMode::Image2D:
            textWidth = std::max(widthOf("X8888888888 Y8888888888 | Raw G 65535 | RGB 255 255 255"),
                                 widthOf("X8888888888 Y8888888888 | Mono -8.88888888888e+88"));
            break;
        case GraphicsDisplayMode::Range2D:
            textWidth = widthOf("X-8.8888888e+88 mm Y-8.8888888e+88 mm | Confidence -8.8888888e+88 mm");
            break;
        case GraphicsDisplayMode::Surface3D:
        case GraphicsDisplayMode::PointCloud3D:
            textWidth = std::max(widthOf("Point 8888888888888888888  X -888888.888  Y -888888.888  Z -888888.888  S -888888.888"),
                                 widthOf("Point 8888888888888888888  X -888888.888  Y -888888.888  Z -888888.888  RGB [255, 255, 255]"));
            break;
        }
        const QMargins padding = contentsMargins();
        return QSize(textWidth + padding.left() + padding.right(),
                     QLabel::sizeHint().height());
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QFrame::paintEvent(event);
        const QRect area = contentsRect();
        QStylePainter painter(this);
        painter.drawItemText(area, Qt::AlignLeading | Qt::AlignVCenter, palette(), isEnabled(),
                             fontMetrics().elidedText(toolTip(), Qt::ElideRight, area.width()),
                             foregroundRole());
    }

private:
    GraphicsDisplayMode m_mode = GraphicsDisplayMode::Image2D;
};

namespace
{
/** @brief Reserves the natural styled width without feeding a minimum back into QLabel's hint. */
class StatusSummaryLabel final : public QLabel
{
public:
    using QLabel::QLabel;
    QSize minimumSizeHint() const override { return sizeHint(); }
};
constexpr int kStatusWidgetGapPx = 8;
constexpr int kStatusPointerReservePx = 12;

[[nodiscard]] QString monoWindowText(const ImageColorView& view)
{
    return QStringLiteral("%1-bit @ LSB+%2").arg(view.monoWindowBits).arg(view.monoShift);
}

struct MonoShiftRow
{
    QWidget* host;
    QSlider* slider;
    QLabel* valueLabel;
};

/** @brief Keeps the save file name inside the status bubble while retaining its full text. */
class SaveStatusTextLabel final : public QLabel
{
public:
    explicit SaveStatusTextLabel(QWidget* parent = nullptr) : QLabel(parent)
    {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
        setMinimumWidth(0);
    }

    void setFullText(const QString& text)
    {
        if (_fullText == text) return;
        _fullText = text;
        updateText();
        updateGeometry();
    }

    QSize sizeHint() const override
    {
        const QMargins padding = contentsMargins();
        // Elision compares the fractional glyph advances against the available
        // width. Round up so the preferred size can show the complete name.
        const int textWidth = qCeil(QFontMetricsF(font()).horizontalAdvance(_fullText));
        return QSize(textWidth + padding.left() + padding.right(), QLabel::sizeHint().height());
    }

    QSize minimumSizeHint() const override
    {
        return QSize(0, QLabel::minimumSizeHint().height());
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
        QLabel::setText(fontMetrics().elidedText(_fullText, Qt::ElideMiddle, contentsRect().width()));
    }

    QString _fullText;
};

/** @brief Creates the shared mono-window row without connecting owner signals. */
[[nodiscard]] MonoShiftRow createMonoShiftRow(QWidget* parent, const ImageColorView& activeView,
                                             const bool namedControls)
{
    auto* host = new QWidget(parent);
    auto* layout = new QHBoxLayout(host);
    auto* label = new QLabel(QStringLiteral("MSB"), host);
    auto* slider = new QSlider(Qt::Horizontal, host);
    auto* rightLabel = new QLabel(QStringLiteral("LSB"), host);
    auto* valueLabel = new QLabel(host);
    if (namedControls)
    {
        slider->setObjectName(QStringLiteral("GraphicsColorMonoShift"));
        valueLabel->setObjectName(QStringLiteral("GraphicsColorMonoValue"));
    }
    const int maxShift = std::max(0, static_cast<int>(activeView.monoSourceBits)
                                      - static_cast<int>(activeView.monoWindowBits));
    const int sliderValue = maxShift - std::min<int>(activeView.monoShift, maxShift);

    layout->setProperty("layoutRole", "header");
    slider->setMinimum(0);
    slider->setMaximum(maxShift);
    slider->setSingleStep(1);
    slider->setPageStep(1);
    slider->setValue(sliderValue);
    valueLabel->setMinimumWidth(96);
    valueLabel->setText(monoWindowText(activeView));

    layout->addWidget(label);
    layout->addWidget(slider, 1);
    layout->addWidget(rightLabel);
    layout->addWidget(valueLabel);
    return {host, slider, valueLabel};
}

[[nodiscard]] int statusWidgetWidth(const QWidget* widget, const QString& text)
{
    if (widget == nullptr || text.isEmpty())
    {
        return 0;
    }

    return widget->sizeHint().width();
}

}

GraphicsEngineChrome::GraphicsEngineChrome(QWidget* parent)
    : QObject(parent)
    , m_toolBar(new QToolBar(parent))
    , m_statusBar(new QStatusBar(parent))
    , m_statusModeLabel(new QLabel(m_statusBar))
    , m_statusSummaryLabel(new StatusSummaryLabel(m_statusBar))
    , m_statusSaveBubble(new QWidget(m_statusBar))
    , m_statusPointerLabel(new GraphicsPointerStatusLabel(m_statusBar))
    , m_toolbarZoomLabel(new QLabel(parent))
    , m_statusFpsLabel(new QLabel(m_statusBar))
    , m_statusModeButton(new QToolButton(m_statusBar))
    , m_statusViewButton(new QToolButton(m_statusBar))
    , m_modeMenu(new QMenu(m_statusModeButton))
    , m_viewMenu(new QMenu(m_statusViewButton))
{
    buildActions();
    buildWidgets();
    updateModeAvailability(false, false, false, false);
}

QToolBar* GraphicsEngineChrome::toolBar() const noexcept
{
    return m_toolBar;
}

QStatusBar* GraphicsEngineChrome::statusBar() const noexcept
{
    return m_statusBar;
}

void GraphicsEngineChrome::applyPalette(const QPalette& palette)
{
    m_toolBar->setPalette(palette);
    m_statusBar->setPalette(palette);
}

void GraphicsEngineChrome::rebuildToolBar(const GraphicsDisplayMode mode,
                                          const bool canSaveImage,
                                          const QList<QAction*>& activeViewActions,
                                          QAction* groupEndViewAction)
{
    const bool groupEndVisible = groupEndViewAction != nullptr && groupEndViewAction->isVisible();
    if (m_toolBarBuilt
        && m_rebuiltToolBarMode == mode
        && m_rebuiltCanSave == canSaveImage
        && m_rebuiltViewActions == activeViewActions
        && m_rebuiltGroupEndAction == groupEndViewAction
        && m_rebuiltGroupEndVisible == groupEndVisible)
    {
        return;
    }

    m_toolBarBuilt = true;
    m_rebuiltToolBarMode = mode;
    m_rebuiltCanSave = canSaveImage;
    m_rebuiltViewActions = activeViewActions;
    m_rebuiltGroupEndAction = groupEndViewAction;
    m_rebuiltGroupEndVisible = groupEndVisible;

    m_toolBar->clear();

    m_toolBar->addAction(m_actionOpenFile);

    // View mode switching moved to the statusbar popup. The toolbar keeps only
    // direct manipulation actions for the active backend.
    m_toolBar->addAction(m_actionSaveImage);
    m_toolBar->addSeparator();

    // The 2D zoom cluster groups zoom-out, the percentage readout, and
    // zoom-in into one segment: the viewer passes those actions first.
    const bool showZoomSlot = (mode == GraphicsDisplayMode::Image2D
                               || mode == GraphicsDisplayMode::Range2D)
        && activeViewActions.size() >= 2
        && activeViewActions.at(0) != nullptr && activeViewActions.at(1) != nullptr;
    int firstStandaloneIndex = 0;
    if (showZoomSlot)
    {
        m_toolbarZoomOutButton->setDefaultAction(activeViewActions.at(0));
        m_toolbarZoomInButton->setDefaultAction(activeViewActions.at(1));
        // The cluster reads as plain − % +: glyph text replaces the borrowed
        // magnifier artwork, while tooltips still come from the actions.
        m_toolbarZoomOutButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
        m_toolbarZoomOutButton->setText(QStringLiteral("−"));
        m_toolbarZoomInButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
        m_toolbarZoomInButton->setText(QStringLiteral("+"));
        m_toolBar->addAction(m_actionToolbarZoomLeftSpacer);
        m_toolBar->addAction(m_actionToolbarZoom);
        // The cluster-to-original gap is one toolbar spacing wider than the
        // original-to-fit gap; this spacer adds that missing spacing step.
        m_toolBar->addAction(m_actionToolbarZoomSpacer);
        firstStandaloneIndex = 2;
    }
    for (int index = firstStandaloneIndex; index < activeViewActions.size(); ++index)
    {
        if (QAction* action = activeViewActions.at(index); action != nullptr)
        {
            m_toolBar->addAction(action);
        }
    }
    const bool hasGroupEndAction = groupEndViewAction != nullptr && groupEndViewAction->isVisible();
    m_toolBar->addSeparator();
    if (hasGroupEndAction)
    {
        m_toolBar->addAction(groupEndViewAction);
    }
    m_toolBar->addAction(m_actionAnalysisPanel);
    m_toolBar->addAction(m_actionSettings);

    m_saveImageEnabled = canSaveImage;
    m_actionSaveImage->setEnabled(canSaveImage && !m_saveInProgress);
    syncCheckedMode(mode);
}

void GraphicsEngineChrome::setSaveImageEnabled(const bool enabled)
{
    if (m_saveImageEnabled == enabled)
    {
        return;
    }

    m_saveImageEnabled = enabled;
    m_actionSaveImage->setEnabled(enabled && !m_saveInProgress);
}

void GraphicsEngineChrome::setSaveInProgress(const QString& filePath)
{
    const bool active = !filePath.isEmpty();
    m_saveInProgress = active;
    m_statusSaveFileName = active ? QFileInfo(filePath).fileName() : QString();
    if (active)
    {
        auto* text = static_cast<SaveStatusTextLabel*>(m_statusSaveText);
        if (text) text->setFullText(tr("Saving %1…").arg(m_statusSaveFileName));
        const QString description = tr("Saving to %1").arg(filePath);
        m_statusSaveBubble->setToolTip(description);
        m_statusSaveBubble->setAccessibleDescription(description);
    }
    else
    {
        static_cast<SaveStatusTextLabel*>(m_statusSaveText)->setFullText({});
        m_statusSaveBubble->setToolTip({});
        m_statusSaveBubble->setAccessibleDescription({});
    }
    m_statusSaveSpinner->setActive(active);
    m_statusSaveBubble->setVisible(active);
    m_actionSaveImage->setEnabled(m_saveImageEnabled && !m_saveInProgress);
    updateStatusVisibility();
}

void GraphicsEngineChrome::updateModeAvailability(const bool hasImage,
                                                  const bool hasRange,
                                                  const bool hasSurface,
                                                  const bool hasPointCloud)
{
    if (m_modeAvailabilityInitialized && m_hasImageMode == hasImage
        && m_hasRangeMode == hasRange
        && m_hasSurfaceMode == hasSurface
        && m_hasPointCloudMode == hasPointCloud)
    {
        return;
    }

    m_modeAvailabilityInitialized = true;
    m_hasImageMode = hasImage;
    m_hasRangeMode = hasRange;
    m_hasSurfaceMode = hasSurface;
    m_hasPointCloudMode = hasPointCloud;

    m_actionModeImage2D->setEnabled(hasImage);
    m_actionModeRange2D->setEnabled(hasRange);
    m_actionModeSurface3D->setEnabled(hasSurface);
    m_actionModePointCloud3D->setEnabled(hasPointCloud);
    m_actionModeImage2D->setVisible(hasImage);
    m_actionModeRange2D->setVisible(hasRange);
    m_actionModeSurface3D->setVisible(hasSurface);
    m_actionModePointCloud3D->setVisible(hasPointCloud);

    const int availableCount = int(hasImage) + int(hasRange) + int(hasSurface) + int(hasPointCloud);
    m_statusModeButton->setEnabled(availableCount > 1);
    // Mode-widget visibility has one writer, updateStatusVisibility(), so the width sacrifice applies
    // whichever of the availability and the status texts changed last.
    updateStatusVisibility();
}

void GraphicsEngineChrome::updateColorViewMenu(const ColorLayerModel model,
                                               const ImageColorView activeView,
                                               const bool enabled)
{
    m_rangeChannelViewEnabled = false;
    if (isSameViewMenuState(model, activeView, enabled) && !m_viewMenu->isEmpty())
    {
        return;
    }

    m_viewMenu->clear();

    auto addChannelActions = [this, activeView](const ColorLayerModel layerModel)
    {
        const QStringList labels = ColorLayerCatalog::channelLabels(layerModel);
        const quint8 allMask = ColorLayerCatalog::allMaskForModel(layerModel);
        auto* fullAction = m_viewMenu->addAction(ColorLayerCatalog::modelName(layerModel));
        fullAction->setCheckable(true);
        fullAction->setChecked(activeView.model == layerModel && activeView.mask == allMask);
        fullAction->setProperty("colorChannelMask", allMask);
        fullAction->setProperty("colorFullSelection", true);
        m_viewMenu->addSeparator();

        QList<QAction*> channelActions;
        channelActions.reserve(labels.size());
        for (int index = 0; index < labels.size(); ++index)
        {
            auto* action = m_viewMenu->addAction(labels[index]);
            action->setCheckable(true);
            action->setChecked(activeView.model == layerModel && (activeView.mask & (1U << index)) != 0U);
            action->setProperty("colorChannelMask", 1U << index);
            channelActions.push_back(action);
        }

        connect(fullAction, &QAction::triggered, this, [this, layerModel, allMask, fullAction, channelActions]()
        {
            if (!fullAction->isChecked())
            {
                fullAction->setChecked(true);
                return;
            }
            for (QAction* action : channelActions)
            {
                action->setChecked(true);
            }
            emit colorViewRequested({layerModel, allMask});
        });

        for (int index = 0; index < channelActions.size(); ++index)
        {
            connect(channelActions[index], &QAction::triggered, this, [this, layerModel, allMask, fullAction, channelActions]()
            {
                quint8 mask = 0U;
                for (int actionIndex = 0; actionIndex < channelActions.size(); ++actionIndex)
                {
                    if (channelActions[actionIndex]->isChecked())
                    {
                        mask = static_cast<quint8>(mask | (1U << actionIndex));
                    }
                }
                if (mask == 0U)
                {
                    channelActions.front()->setChecked(true);
                    mask = 0x01U;
                }

                fullAction->setChecked(mask == allMask);
                emit colorViewRequested({layerModel, mask});
            });
        }
    };

    if (ColorLayerCatalog::allMaskForModel(model) != 0U)
    {
        addChannelActions(model);
    }
    else if (model == ColorLayerModel::Mono)
    {
        const auto [host, slider, valueLabel] = createMonoShiftRow(m_viewMenu, activeView, true);

        auto* action = new QWidgetAction(m_viewMenu);
        action->setDefaultWidget(host);
        m_viewMenu->addAction(action);

        connect(slider, &QSlider::valueChanged, this, [this, valueLabel](const int value)
        {
            ImageColorView nextView = m_activeView;
            nextView.model = ColorLayerModel::Mono;
            const int maxShift = std::max(0, static_cast<int>(nextView.monoSourceBits) - static_cast<int>(nextView.monoWindowBits));
            nextView.monoShift = static_cast<quint8>(maxShift - value);
            m_activeView = nextView;
            valueLabel->setText(monoWindowText(nextView));
            emit colorViewRequested(nextView);
        });
    }

    m_activeViewModel = model;
    m_activeView = activeView;
    m_colorViewEnabled = enabled;
    m_statusViewButton->setEnabled(enabled && !m_viewMenu->isEmpty());
}

void GraphicsEngineChrome::updateColorViewState(const ColorLayerModel model,
                                                const ImageColorView activeView,
                                                const bool enabled)
{
    if (m_activeViewModel != model || m_rangeChannelViewEnabled || m_viewMenu->isEmpty())
    {
        updateColorViewMenu(model, activeView, enabled);
        return;
    }
    // Keep live menu actions/widgets intact while synchronizing external and wheel changes.
    for (auto* action : m_viewMenu->actions())
    {
        const auto channelMask = action->property("colorChannelMask");
        if (!channelMask.isValid()) continue;
        const unsigned mask = channelMask.toUInt();
        const QSignalBlocker blocker(action);
        action->setChecked(action->property("colorFullSelection").toBool()
            ? activeView.mask == mask : (activeView.mask & mask) != 0);
    }
    if (auto* slider = m_viewMenu->findChild<QSlider*>(QStringLiteral("GraphicsColorMonoShift")))
    {
        const QSignalBlocker blocker(slider);
        const int maximum = std::max(0, int(activeView.monoSourceBits) - int(activeView.monoWindowBits));
        slider->setMaximum(maximum);
        slider->setValue(maximum - std::min<int>(activeView.monoShift, maximum));
        if (auto* label = m_viewMenu->findChild<QLabel*>(QStringLiteral("GraphicsColorMonoValue")))
            label->setText(monoWindowText(activeView));
    }
    m_rangeChannelViewEnabled = false;
    m_activeViewModel = model;
    m_activeView = activeView;
    m_colorViewEnabled = enabled;
    m_statusViewButton->setEnabled(enabled && !m_viewMenu->isEmpty());
}

void GraphicsEngineChrome::updateRangeChannelMenu(const RangeFrameChannel activeChannel,
                                                  const bool hasIntensity,
                                                  const bool hasConfidence,
                                                  const ImageColorView activeView,
                                                  const bool enabled)
{
    const bool buttonEnabled = enabled;
    if (m_rangeChannelViewEnabled == enabled
        && m_activeRangeChannel == activeChannel
        && m_hasRangeIntensityChannel == hasIntensity
        && m_hasRangeConfidenceChannel == hasConfidence
        && ColorLayerCatalog::sameView(m_activeView, activeView)
        && !m_viewMenu->isEmpty())
    {
        m_statusViewButton->setEnabled(buttonEnabled);
        return;
    }

    m_viewMenu->clear();
    auto* group = new QActionGroup(m_viewMenu);
    group->setExclusive(true);

    auto addChannelAction = [this, group, activeChannel](const QString& text,
                                                        const RangeFrameChannel channel,
                                                        const bool available)
    {
        auto* action = m_viewMenu->addAction(text);
        action->setCheckable(true);
        action->setChecked(activeChannel == channel);
        action->setEnabled(available);
        group->addAction(action);
        connect(action, &QAction::triggered, this, [this, channel]()
        {
            emit rangeChannelRequested(channel);
        });
    };

    addChannelAction(tr("Range"), RangeFrameChannel::Range, true);
    addChannelAction(tr("Intensity"), RangeFrameChannel::Intensity, hasIntensity);
    addChannelAction(tr("Confidence"), RangeFrameChannel::Confidence, hasConfidence);

    // Keep the Mono window control visible for layout compatibility, but the
    // Range2D renderer presents an RGB image and does not use the Mono window.
    m_viewMenu->addSeparator();
    const auto [host, slider, valueLabel] = createMonoShiftRow(m_viewMenu, activeView, false);

    host->setEnabled(false);

    auto* action = new QWidgetAction(m_viewMenu);
    action->setDefaultWidget(host);
    m_viewMenu->addAction(action);
    connect(slider, &QSlider::valueChanged, this, [this, valueLabel](const int value)
    {
        ImageColorView nextView = m_activeView;
        nextView.model = ColorLayerModel::Mono;
        const int maximumShift = std::max(0, static_cast<int>(nextView.monoSourceBits)
                                              - static_cast<int>(nextView.monoWindowBits));
        nextView.monoShift = static_cast<quint8>(maximumShift - value);
        m_activeView = nextView;
        valueLabel->setText(monoWindowText(nextView));
        emit colorViewRequested(nextView);
    });

    m_activeRangeChannel = activeChannel;
    m_hasRangeIntensityChannel = hasIntensity;
    m_hasRangeConfidenceChannel = hasConfidence;
    m_activeViewModel = ColorLayerModel::Mono;
    m_activeView = activeView;
    m_rangeChannelViewEnabled = enabled;
    m_colorViewEnabled = false;
    m_statusViewButton->setEnabled(buttonEnabled);
}

bool GraphicsEngineChrome::eventFilter(QObject* watched, QEvent* event)
{
    if ((watched == m_statusViewButton || watched == m_viewMenu)
        && event->type() == QEvent::Wheel)
    {
        auto* wheelEvent = static_cast<QWheelEvent*>(event);
        if (shiftMonoView(wheelEvent->angleDelta().y()))
        {
            event->accept();
            return true;
        }
    }

    if (watched == m_statusBar && event->type() == QEvent::Resize)
    {
        updateStatusVisibility();
    }

    if (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange
        || event->type() == QEvent::LanguageChange || event->type() == QEvent::LocaleChange
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
        || event->type() == QEvent::DevicePixelRatioChange
#endif
    )
    {
        // Widget event filters run before Qt updates the styled size hints.
        if (!m_statusMetricsRefresh.isActive()) m_statusMetricsRefresh.start();
    }

    return QObject::eventFilter(watched, event);
}

bool GraphicsEngineChrome::shiftMonoView(const int delta)
{
    if (m_rangeChannelViewEnabled
        || !m_colorViewEnabled
        || m_activeViewModel != ColorLayerModel::Mono
        || delta == 0)
    {
        return false;
    }

    const int maxShift = std::max(0, static_cast<int>(m_activeView.monoSourceBits) - static_cast<int>(m_activeView.monoWindowBits));
    const int step = (delta > 0) ? -1 : 1;
    const int nextShift = std::clamp(static_cast<int>(m_activeView.monoShift) + step, 0, maxShift);
    if (nextShift == m_activeView.monoShift)
    {
        return true;
    }

    m_activeView.model = ColorLayerModel::Mono;
    m_activeView.monoShift = static_cast<quint8>(nextShift);
    emit colorViewRequested(m_activeView);
    return true;
}

bool GraphicsEngineChrome::isSameViewMenuState(const ColorLayerModel model,
                                               const ImageColorView& activeView,
                                               const bool enabled) const noexcept
{
    return m_activeViewModel == model
        && m_colorViewEnabled == enabled
        && m_activeView.model == activeView.model
        && m_activeView.mask == activeView.mask
        && m_activeView.monoSourceBits == activeView.monoSourceBits
        && m_activeView.monoWindowBits == activeView.monoWindowBits
        && m_activeView.monoShift == activeView.monoShift;
}

void GraphicsEngineChrome::updateToolbarZoomWidth()
{
    if (m_toolbarZoomLabel == nullptr) return;
    // Reserve three percentage digits (999%) so the neighbouring zoom actions
    // stay still in normal use; rarer longer readouts widen the slot instead
    // of leaving a permanently wide, empty readout.
    const QMargins padding = m_toolbarZoomLabel->contentsMargins();
    const int width = m_toolbarZoomLabel->fontMetrics().horizontalAdvance(QStringLiteral("999%"))
        + padding.left() + padding.right();
    if (m_toolbarZoomLabel->minimumWidth() != width)
    {
        m_toolbarZoomLabel->setMinimumWidth(width);
    }
}

void GraphicsEngineChrome::updateStatusVisibility()
{
    const int summaryWidth = statusWidgetWidth(m_statusSummaryLabel, m_statusSummaryText);
    const int modeCount = int(m_hasImageMode) + int(m_hasRangeMode)
                        + int(m_hasSurfaceMode) + int(m_hasPointCloudMode);
    QWidget* const modeWidget = modeCount > 1 ? static_cast<QWidget*>(m_statusModeButton)
                                              : static_cast<QWidget*>(m_statusModeLabel);

    // QStatusBar draws permanent widgets over normal ones when the row is too
    // narrow, and divides the remaining width evenly instead of honouring each
    // label's size hint. Keep only as many other widgets as fit; the summary is
    // never dropped.
    struct StatusSlot
    {
        QWidget* widget;
        int width;
    };
    QList<StatusSlot> candidates;
    const auto appendSlot = [&candidates](QWidget* widget, const QString& text) {
        const int width = statusWidgetWidth(widget, text);
        if (width > 0)
        {
            candidates.append({widget, width});
        }
    };
    appendSlot(m_statusFpsLabel, m_statusFpsText);
    appendSlot(modeWidget, m_statusModeText);
    appendSlot(m_statusViewButton, m_statusViewText);

    int requiredWidth = kStatusPointerReservePx;
    if (summaryWidth > 0)
    {
        requiredWidth += summaryWidth + kStatusWidgetGapPx;
    }
    if (m_saveInProgress)
    {
        requiredWidth += statusWidgetWidth(m_statusSaveBubble, m_statusSaveFileName) + kStatusWidgetGapPx;
    }
    for (const StatusSlot& candidate : candidates)
    {
        requiredWidth += candidate.width + kStatusWidgetGapPx;
    }

    const int availableWidth = m_statusBar->contentsRect().width();
    // Use the space left by higher-priority chips. This capacity depends on
    // the row and its metrics, so successive samples never change the budget.
    const int pointerWidth = std::min(m_statusPointerLabel->sizeHint().width(),
                                      availableWidth - requiredWidth - kStatusWidgetGapPx);
    const bool showPointer = !m_statusPointerLabel->toolTip().isEmpty()
        && pointerWidth >= m_statusPointerLabel->minimumReadoutWidth();
    if (showPointer && m_statusPointerLabel->maximumWidth() != pointerWidth)
        m_statusPointerLabel->setMaximumWidth(pointerWidth);
    if (showPointer == m_statusPointerLabel->isHidden())
        m_statusPointerLabel->setVisible(showPointer);

    while (requiredWidth > availableWidth && !candidates.isEmpty())
    {
        // Candidates are ordered by sacrifice priority: telemetry first, the
        // mode and view controls last because they are the user's live controls.
        const StatusSlot dropped = candidates.takeFirst();
        requiredWidth -= dropped.width + kStatusWidgetGapPx;
    }

    const auto kept = [&candidates](const QWidget* widget) {
        for (const StatusSlot& candidate : candidates)
        {
            if (candidate.widget == widget) return true;
        }
        return false;
    };
    const auto apply = [&kept](QWidget* widget) {
        const bool visible = kept(widget);
        if (visible == widget->isHidden()) widget->setVisible(visible);
    };
    apply(m_statusModeLabel);
    apply(m_statusModeButton);
    apply(m_statusFpsLabel);
    apply(m_statusViewButton);
}

void GraphicsEngineChrome::syncCheckedMode(const GraphicsDisplayMode mode)
{
    m_actionModeImage2D->setChecked(mode == GraphicsDisplayMode::Image2D);
    m_actionModeRange2D->setChecked(mode == GraphicsDisplayMode::Range2D);
    m_actionModeSurface3D->setChecked(mode == GraphicsDisplayMode::Surface3D);
    m_actionModePointCloud3D->setChecked(mode == GraphicsDisplayMode::PointCloud3D);

    QAction* activeModeAction = nullptr;
    switch (mode)
    {
    case GraphicsDisplayMode::Image2D:
        activeModeAction = m_actionModeImage2D;
        break;
    case GraphicsDisplayMode::Range2D:
        activeModeAction = m_actionModeRange2D;
        break;
    case GraphicsDisplayMode::Surface3D:
        activeModeAction = m_actionModeSurface3D;
        break;
    case GraphicsDisplayMode::PointCloud3D:
        activeModeAction = m_actionModePointCloud3D;
        break;
    }

    m_statusModeButton->setIcon(activeModeAction != nullptr ? activeModeAction->icon() : QIcon());
    m_statusPointerLabel->setDisplayMode(mode);
    updateStatusVisibility();
}

void GraphicsEngineChrome::setStatusTexts(const QString& modeText,
                                          const QString& viewText,
                                          const QString& summaryText,
                                          const QString& pointerText,
                                          const QString& zoomText,
                                          const QString& fpsText)
{
    bool layoutChanged = false;
    const auto updateText = [&layoutChanged](auto* widget, QString& cached, const QString& text) {
        if (cached == text) return;
        cached = text;
        widget->setText(text);
        layoutChanged = true;
    };
    if (m_statusModeText != modeText)
    {
        m_statusModeButton->setText(modeText);
        updateText(m_statusModeLabel, m_statusModeText, modeText);
    }
    if (m_statusSummaryText != summaryText)
    {
        updateText(m_statusSummaryLabel, m_statusSummaryText, summaryText);
        m_statusSummaryLabel->setToolTip(summaryText);
        m_statusSummaryLabel->setVisible(!summaryText.isEmpty());
    }
    updateText(m_statusViewButton, m_statusViewText, viewText);
    if (m_toolbarZoomText != zoomText)
    {
        m_toolbarZoomText = zoomText;
        m_toolbarZoomLabel->setText(zoomText);
        const bool zoomVisible = !zoomText.isEmpty();
        m_actionToolbarZoom->setVisible(zoomVisible);
        m_actionToolbarZoomSpacer->setVisible(zoomVisible);
        m_actionToolbarZoomLeftSpacer->setVisible(zoomVisible);
    }
    updateText(m_statusFpsLabel, m_statusFpsText, fpsText);
    if (m_statusPointerLabel->setReadout(pointerText) || layoutChanged) updateStatusVisibility();
}

void GraphicsEngineChrome::setPointerStatusText(const QString& text)
{
    if (m_statusPointerLabel->setReadout(text)) updateStatusVisibility();
}

void GraphicsEngineChrome::setNativeTileDisplayed(const bool displayed)
{
    if (m_nativeTileDisplayed == displayed)
    {
        return;
    }

    m_nativeTileDisplayed = displayed;
    updateSummaryPresentationPath();
}

void GraphicsEngineChrome::setFitSamplingDisplayed(const bool displayed)
{
    if (m_fitSamplingDisplayed == displayed)
    {
        return;
    }
    m_fitSamplingDisplayed = displayed;
    updateSummaryPresentationPath();
}

void GraphicsEngineChrome::updateSummaryPresentationPath()
{
    m_statusSummaryLabel->setProperty(
        "performancePath",
        m_nativeTileDisplayed
            ? QVariant(QStringLiteral("native-tile"))
            : (m_fitSamplingDisplayed
                ? QVariant(QStringLiteral("fit-sampling")) : QVariant()));
    if (QStyle* style = m_statusSummaryLabel->style())
    {
        style->unpolish(m_statusSummaryLabel);
        style->polish(m_statusSummaryLabel);
    }
    m_statusSummaryLabel->update();
}

void GraphicsEngineChrome::setAnalysisPanelVisible(const bool visible)
{
    const QSignalBlocker blocker(m_actionAnalysisPanel);
    m_actionAnalysisPanel->setChecked(visible);
}

void GraphicsEngineChrome::setAnalysisPanelAvailable(const bool available)
{
    const QSignalBlocker blocker(m_actionAnalysisPanel);
    m_actionAnalysisPanel->setEnabled(available);
    if (!available)
    {
        m_actionAnalysisPanel->setChecked(false);
    }
}

void GraphicsEngineChrome::setSettingsPanelVisible(const bool visible)
{
    const QSignalBlocker blocker(m_actionSettings);
    m_actionSettings->setChecked(visible);
}

void GraphicsEngineChrome::buildActions()
{
    m_modeMenu->setObjectName(QStringLiteral("EngineModeMenu"));
    m_modeMenu->setProperty("menuPresentation", QStringLiteral("icons"));
    auto* modeActionGroup = new QActionGroup(this);
    modeActionGroup->setExclusive(true);

    const QIcon openIcon(QStringLiteral(":/Resources/icon/image-48.png"));
    const QIcon saveIcon(QStringLiteral(":/Resources/icon/save-48.png"));
    const QIcon imageIcon(QStringLiteral(":/Resources/icon/image-view-48.png"));
    const QIcon rangeIcon(QStringLiteral(":/Resources/icon/depth-48.png"));
    const QIcon surfaceIcon(QStringLiteral(":/Resources/icon/orthogonal-view-48.png"));
    const QIcon pointCloudIcon(QStringLiteral(":/Resources/icon/map-grid-48.png"));
    const QIcon analysisIcon(QStringLiteral(":/Resources/icon/info-48.png"));
    const QIcon settingsIcon(QStringLiteral(":/Resources/icon/setting-48.png"));

    m_actionOpenFile = new QAction(openIcon, tr("Open"), this);
    m_actionSaveImage = new QAction(saveIcon, tr("Save"), this);
    m_actionSettings = new QAction(settingsIcon, tr("Settings"), this);
    m_actionAnalysisPanel = new QAction(analysisIcon, tr("Analysis"), this);
    m_actionModeImage2D = new QAction(imageIcon, tr("Image"), this);
    m_actionModeRange2D = new QAction(rangeIcon, tr("Range"), this);
    m_actionModeSurface3D = new QAction(surfaceIcon, tr("Surface"), this);
    m_actionModePointCloud3D = new QAction(pointCloudIcon, tr("PointCloud"), this);
    m_actionModeImage2D->setCheckable(true);
    m_actionModeRange2D->setCheckable(true);
    m_actionModeSurface3D->setCheckable(true);
    m_actionModePointCloud3D->setCheckable(true);
    m_actionAnalysisPanel->setCheckable(true);
    m_actionAnalysisPanel->setEnabled(false);
    m_actionSettings->setCheckable(true);

    modeActionGroup->addAction(m_actionModeImage2D);
    modeActionGroup->addAction(m_actionModeRange2D);
    modeActionGroup->addAction(m_actionModeSurface3D);
    modeActionGroup->addAction(m_actionModePointCloud3D);

    connect(m_actionOpenFile, &QAction::triggered, this, &GraphicsEngineChrome::openFileRequested);
    connect(m_actionSaveImage, &QAction::triggered, this, &GraphicsEngineChrome::saveImageRequested);
    connect(m_actionSettings,
            &QAction::toggled,
            this,
            &GraphicsEngineChrome::settingsPanelVisibilityRequested);
    connect(m_actionAnalysisPanel,
            &QAction::toggled,
            this,
            &GraphicsEngineChrome::analysisPanelVisibilityRequested);
    connect(m_actionModeImage2D, &QAction::triggered, this, [this]() { emit displayModeRequested(GraphicsDisplayMode::Image2D); });
    connect(m_actionModeRange2D, &QAction::triggered, this, [this]() { emit displayModeRequested(GraphicsDisplayMode::Range2D); });
    connect(m_actionModeSurface3D, &QAction::triggered, this, [this]() { emit displayModeRequested(GraphicsDisplayMode::Surface3D); });
    connect(m_actionModePointCloud3D, &QAction::triggered, this, [this]() { emit displayModeRequested(GraphicsDisplayMode::PointCloud3D); });

    m_actionToolbarZoom = new QWidgetAction(this);
    m_actionToolbarZoom->setVisible(false);
    m_actionToolbarZoomSpacer = new QWidgetAction(this);
    m_actionToolbarZoomSpacer->setVisible(false);
    m_actionToolbarZoomLeftSpacer = new QWidgetAction(this);
    m_actionToolbarZoomLeftSpacer->setVisible(false);

    m_modeMenu->addAction(m_actionModeImage2D);
    m_modeMenu->addAction(m_actionModeRange2D);
    m_modeMenu->addAction(m_actionModeSurface3D);
    m_modeMenu->addAction(m_actionModePointCloud3D);
}

void GraphicsEngineChrome::buildWidgets()
{
    m_toolBar->setIconSize(QSize(18, 18));
    m_toolBar->setMovable(false);
    m_toolBar->setFloatable(false);
    m_toolBar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_toolBar->setContextMenuPolicy(Qt::PreventContextMenu);
    m_toolBar->setObjectName(QStringLiteral("EngineToolBar"));

    m_statusBar->setSizeGripEnabled(false);
    m_statusBar->setContentsMargins(0, 0, 0, 0);
    m_statusBar->setObjectName(QStringLiteral("EngineStatusBar"));

    m_statusModeLabel->setObjectName(QStringLiteral("EngineStatusMode"));
    m_statusSummaryLabel->setObjectName(QStringLiteral("EngineStatusSummary"));
    m_statusSaveBubble->setObjectName(QStringLiteral("EngineStatusSave"));
    m_statusSaveBubble->setProperty("statusRole", QStringLiteral("save"));
    m_statusSaveBubble->setAttribute(Qt::WA_StyledBackground, true);
    m_statusSaveBubble->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    m_statusSaveBubble->setFocusPolicy(Qt::NoFocus);
    auto* saveLayout = new QHBoxLayout(m_statusSaveBubble);
    saveLayout->setContentsMargins(0, 0, 0, 0);
    saveLayout->setSpacing(6);
    m_statusSaveSpinner = new GraphicsSaveWaitSpinner(m_statusSaveBubble);
    m_statusSaveSpinner->setObjectName(QStringLiteral("EngineStatusSaveSpinner"));
    m_statusSaveText = new SaveStatusTextLabel(m_statusSaveBubble);
    m_statusSaveText->setObjectName(QStringLiteral("EngineStatusSaveText"));
    saveLayout->addWidget(m_statusSaveSpinner, 0, Qt::AlignVCenter);
    saveLayout->addWidget(m_statusSaveText, 1);
    m_statusSaveBubble->hide();
    m_statusPointerLabel->setObjectName(QStringLiteral("EngineStatusPointer"));
    m_toolbarZoomLabel->setObjectName(QStringLiteral("EngineToolbarZoom"));
    m_toolbarZoomLabel->setAlignment(Qt::AlignCenter);
    m_toolbarZoomLabel->setFocusPolicy(Qt::NoFocus);
    m_toolbarZoomLabel->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    updateToolbarZoomWidth();

    // One segmented host for zoom-out, the readout, and zoom-in. The buttons
    // borrow the backend actions in rebuildToolBar, so state stays shared.
    m_toolbarZoomCluster = new QWidget(m_toolBar->parentWidget());
    m_toolbarZoomCluster->setObjectName(QStringLiteral("EngineToolbarZoomCluster"));
    // Cap the group at its content height so the toolbar layout cannot
    // stretch the rectangle to the full toolbar height.
    m_toolbarZoomCluster->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto* clusterLayout = new QHBoxLayout(m_toolbarZoomCluster);
    clusterLayout->setAlignment(Qt::AlignVCenter);
    clusterLayout->setContentsMargins(2, 0, 2, 0);
    clusterLayout->setSpacing(2);
    m_toolbarZoomOutButton = new QToolButton(m_toolbarZoomCluster);
    m_toolbarZoomOutButton->setObjectName(QStringLiteral("EngineToolbarZoomOut"));
    m_toolbarZoomOutButton->setIconSize(QSize(18, 18));
    m_toolbarZoomOutButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_toolbarZoomOutButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_toolbarZoomOutButton->setText(QStringLiteral("−"));
    m_toolbarZoomInButton = new QToolButton(m_toolbarZoomCluster);
    m_toolbarZoomInButton->setObjectName(QStringLiteral("EngineToolbarZoomIn"));
    m_toolbarZoomInButton->setIconSize(QSize(18, 18));
    m_toolbarZoomInButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_toolbarZoomInButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_toolbarZoomInButton->setText(QStringLiteral("+"));
    clusterLayout->addWidget(m_toolbarZoomOutButton);
    clusterLayout->addWidget(m_toolbarZoomLabel);
    clusterLayout->addWidget(m_toolbarZoomInButton);
    m_actionToolbarZoom->setDefaultWidget(m_toolbarZoomCluster);

    // Spacer between the cluster and original size: its width plus the extra
    // toolbar spacing step widens that gap past original-to-fit.
    auto* zoomSpacer = new QWidget(m_toolBar->parentWidget());
    zoomSpacer->setObjectName(QStringLiteral("EngineToolbarZoomSpacer"));
    zoomSpacer->setFixedWidth(4);
    zoomSpacer->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    zoomSpacer->setFocusPolicy(Qt::NoFocus);
    zoomSpacer->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_actionToolbarZoomSpacer->setDefaultWidget(zoomSpacer);

    // Matching spacer on the cluster's left, after the toolbar separator.
    auto* zoomLeftSpacer = new QWidget(m_toolBar->parentWidget());
    zoomLeftSpacer->setObjectName(QStringLiteral("EngineToolbarZoomLeftSpacer"));
    zoomLeftSpacer->setFixedWidth(2);
    zoomLeftSpacer->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    zoomLeftSpacer->setFocusPolicy(Qt::NoFocus);
    zoomLeftSpacer->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_actionToolbarZoomLeftSpacer->setDefaultWidget(zoomLeftSpacer);
    m_statusFpsLabel->setObjectName(QStringLiteral("EngineStatusFps"));
    m_statusModeButton->setObjectName(QStringLiteral("EngineStatusModeButton"));
    m_statusModeButton->setProperty("controlRole", "statusBubble");
    m_statusModeButton->setProperty("statusBubbleVariant", "menu");
    m_statusViewButton->setObjectName(QStringLiteral("EngineStatusViewButton"));
    m_statusViewButton->setProperty("controlRole", "statusBubble");
    m_statusViewButton->setProperty("statusBubbleVariant", "menu");
    m_statusPointerLabel->setProperty("statusRole", QStringLiteral("coordinates"));
    m_statusFpsLabel->setProperty("statusRole", QStringLiteral("fps"));
    // Keep the full WxH/point-count text readable: a narrower status bar may
    // drop the other status widgets, but never squeeze this summary below its text.
    m_statusSummaryLabel->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);

    m_statusModeButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_statusModeButton->setIconSize(QSize(16, 16));
    m_statusModeButton->setPopupMode(QToolButton::InstantPopup);
    m_statusModeButton->setMenu(m_modeMenu);
    m_statusModeButton->setAutoRaise(false);
    m_statusViewButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_statusViewButton->setPopupMode(QToolButton::InstantPopup);
    m_statusViewButton->setMenu(m_viewMenu);
    m_statusViewButton->setAutoRaise(false);
    m_viewMenu->installEventFilter(this);
    m_statusBar->installEventFilter(this);

    // Statusbar order is chosen so the mode popup stays at the far left and
    // hover/telemetry remain in the trailing permanent widgets.
    m_statusBar->addWidget(m_statusModeLabel);
    m_statusBar->addWidget(m_statusModeButton);
    m_statusBar->addWidget(m_statusViewButton);
    m_statusBar->addWidget(m_statusSummaryLabel);
    m_statusBar->addWidget(m_statusSaveBubble);
    m_statusBar->addPermanentWidget(m_statusPointerLabel);
    m_statusBar->addPermanentWidget(m_statusFpsLabel);

    m_statusSummaryLabel->hide();
    for (QWidget* chip : {static_cast<QWidget*>(m_statusModeLabel), static_cast<QWidget*>(m_statusModeButton),
                         static_cast<QWidget*>(m_statusViewButton), static_cast<QWidget*>(m_statusPointerLabel),
                         static_cast<QWidget*>(m_statusFpsLabel)})
        chip->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    m_statusMetricsRefresh.setSingleShot(true);
    m_statusMetricsRefresh.setInterval(0);
    connect(&m_statusMetricsRefresh, &QTimer::timeout, this, [this] {
        updateToolbarZoomWidth();
        updateStatusVisibility();
    });
    for (QWidget* chip : {m_statusSaveBubble, static_cast<QWidget*>(m_statusSummaryLabel),
                         static_cast<QWidget*>(m_statusPointerLabel), static_cast<QWidget*>(m_toolbarZoomLabel),
                         static_cast<QWidget*>(m_statusFpsLabel), static_cast<QWidget*>(m_statusModeLabel),
                         static_cast<QWidget*>(m_statusModeButton), static_cast<QWidget*>(m_statusViewButton)})
        chip->installEventFilter(this);
}
