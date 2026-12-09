#include "ImageOverlayScrollBarController.h"

#include <QEasingCurve>
#include <QGraphicsOpacityEffect>
#include <QGraphicsView>
#include <QPropertyAnimation>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSize>
#include <QStyle>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace
{
constexpr int kOverlayScrollBarThickness = 12;
constexpr int kOverlayScrollBarInset = 4;
constexpr int kOverlayScrollBarHideDelayMs = 2000;
constexpr int kOverlayScrollBarViewportLeaveHideDelayMs = 1000;
constexpr int kOverlayScrollBarFadeMs = 140;

void animateOverlayScrollBar(QScrollBar* scrollBar, QPropertyAnimation* animation, const qreal targetOpacity)
{
    auto* effect = qobject_cast<QGraphicsOpacityEffect*>(scrollBar->graphicsEffect());
    if (effect == nullptr)
    {
        return;
    }

    if (targetOpacity > 0.0)
    {
        scrollBar->show();
    }

    const qreal currentOpacity = effect->opacity();
    if (qFuzzyCompare(currentOpacity, targetOpacity))
    {
        if (targetOpacity <= 0.0)
        {
            scrollBar->hide();
        }
        return;
    }

    animation->stop();
    animation->setStartValue(currentOpacity);
    animation->setEndValue(targetOpacity);
    animation->start();
}

void configureFade(QScrollBar* scrollBar, QPropertyAnimation* animation)
{
    animation->setTargetObject(scrollBar->graphicsEffect());
    animation->setPropertyName("opacity");
    animation->setDuration(kOverlayScrollBarFadeMs);
    animation->setEasingCurve(QEasingCurve::OutCubic);
    QObject::connect(animation, &QPropertyAnimation::finished, scrollBar, [scrollBar]()
    {
        auto* effect = qobject_cast<QGraphicsOpacityEffect*>(scrollBar->graphicsEffect());
        if (effect != nullptr && effect->opacity() <= 0.01)
        {
            scrollBar->hide();
        }
    });
}

void configureScrollBar(QScrollBar* scrollBar)
{
    auto* opacityEffect = new QGraphicsOpacityEffect(scrollBar);
    opacityEffect->setOpacity(0.0);
    scrollBar->setGraphicsEffect(opacityEffect);
    scrollBar->setObjectName(QStringLiteral("ImageViewOverlayScrollBar"));
    scrollBar->setFocusPolicy(Qt::NoFocus);
    scrollBar->setAttribute(Qt::WA_TranslucentBackground);
    scrollBar->style()->unpolish(scrollBar);
    scrollBar->style()->polish(scrollBar);
    scrollBar->hide();
}
}

ImageOverlayScrollBarController::ImageOverlayScrollBarController(QGraphicsView* view, QObject* parent)
    : QObject(parent)
    , m_view(view)
    , m_horizontalScrollBar(new QScrollBar(Qt::Horizontal, view->viewport()))
    , m_verticalScrollBar(new QScrollBar(Qt::Vertical, view->viewport()))
    , m_horizontalFadeAnimation(new QPropertyAnimation(this))
    , m_verticalFadeAnimation(new QPropertyAnimation(this))
    , m_hideTimer(new QTimer(this))
{
    m_view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_hideTimer->setSingleShot(true);
    m_hideTimer->setInterval(kOverlayScrollBarHideDelayMs);
    connect(m_hideTimer, &QTimer::timeout, this, &ImageOverlayScrollBarController::hide);

    configureScrollBar(m_horizontalScrollBar);
    configureScrollBar(m_verticalScrollBar);
    configureFade(m_horizontalScrollBar, m_horizontalFadeAnimation);
    configureFade(m_verticalScrollBar, m_verticalFadeAnimation);

    connect(m_horizontalScrollBar, &QScrollBar::valueChanged, this, [this](const int value)
    {
        if (!m_scrollRequestHandler
            || !m_scrollRequestHandler(Qt::Horizontal, value))
        {
            m_view->horizontalScrollBar()->setValue(value);
        }
        if (m_active)
        {
            m_hideTimer->start(kOverlayScrollBarHideDelayMs);
        }
    });
    connect(m_verticalScrollBar, &QScrollBar::valueChanged, this, [this](const int value)
    {
        if (!m_scrollRequestHandler
            || !m_scrollRequestHandler(Qt::Vertical, value))
        {
            m_view->verticalScrollBar()->setValue(value);
        }
        if (m_active)
        {
            m_hideTimer->start(kOverlayScrollBarHideDelayMs);
        }
    });

    auto holdVisible = [this]()
    {
        reveal();
        m_hideTimer->stop();
    };
    auto resumeHide = [this]()
    {
        if (m_active)
        {
            m_hideTimer->start(kOverlayScrollBarHideDelayMs);
        }
    };
    connect(m_horizontalScrollBar, &QScrollBar::sliderPressed, this, holdVisible);
    connect(m_verticalScrollBar, &QScrollBar::sliderPressed, this, holdVisible);
    connect(m_horizontalScrollBar, &QScrollBar::sliderReleased, this, resumeHide);
    connect(m_verticalScrollBar, &QScrollBar::sliderReleased, this, resumeHide);

    auto syncOverlay = [this]()
    {
        sync();
    };
    auto revealOnViewportMoved = [this](int)
    {
        reveal();
    };
    connect(m_view->horizontalScrollBar(), &QScrollBar::rangeChanged, this, syncOverlay);
    connect(m_view->horizontalScrollBar(), &QScrollBar::valueChanged, this, revealOnViewportMoved);
    connect(m_view->verticalScrollBar(), &QScrollBar::rangeChanged, this, syncOverlay);
    connect(m_view->verticalScrollBar(), &QScrollBar::valueChanged, this, revealOnViewportMoved);

    sync();
}

void ImageOverlayScrollBarController::setScrollRequestHandler(
    std::function<bool(Qt::Orientation, int)> handler)
{
    m_scrollRequestHandler = std::move(handler);
}

void ImageOverlayScrollBarController::sync()
{
    const QScrollBar* sourceHorizontal = m_view->horizontalScrollBar();
    const QScrollBar* sourceVertical = m_view->verticalScrollBar();
    const bool horizontalVisible = sourceHorizontal->maximum() > sourceHorizontal->minimum();
    const bool verticalVisible = sourceVertical->maximum() > sourceVertical->minimum();
    const bool scrollable = horizontalVisible || verticalVisible;

    {
        const QSignalBlocker blocker(m_horizontalScrollBar);
        m_horizontalScrollBar->setRange(sourceHorizontal->minimum(), sourceHorizontal->maximum());
        m_horizontalScrollBar->setPageStep(sourceHorizontal->pageStep());
        m_horizontalScrollBar->setSingleStep(sourceHorizontal->singleStep());
        m_horizontalScrollBar->setValue(sourceHorizontal->value());
    }
    {
        const QSignalBlocker blocker(m_verticalScrollBar);
        m_verticalScrollBar->setRange(sourceVertical->minimum(), sourceVertical->maximum());
        m_verticalScrollBar->setPageStep(sourceVertical->pageStep());
        m_verticalScrollBar->setSingleStep(sourceVertical->singleStep());
        m_verticalScrollBar->setValue(sourceVertical->value());
    }

    if (!scrollable)
    {
        m_active = false;
        m_hideTimer->stop();
        m_horizontalFadeAnimation->stop();
        m_verticalFadeAnimation->stop();
        if (auto* effect = qobject_cast<QGraphicsOpacityEffect*>(m_horizontalScrollBar->graphicsEffect()))
        {
            effect->setOpacity(0.0);
        }
        if (auto* effect = qobject_cast<QGraphicsOpacityEffect*>(m_verticalScrollBar->graphicsEffect()))
        {
            effect->setOpacity(0.0);
        }
        m_horizontalScrollBar->hide();
        m_verticalScrollBar->hide();
        updateGeometry();
        return;
    }

    if (!horizontalVisible)
    {
        m_horizontalScrollBar->hide();
    }
    if (!verticalVisible)
    {
        m_verticalScrollBar->hide();
    }
    if (m_active)
    {
        m_horizontalScrollBar->setVisible(horizontalVisible);
        m_verticalScrollBar->setVisible(verticalVisible);
    }
    updateGeometry();
}

void ImageOverlayScrollBarController::reveal()
{
    const QScrollBar* sourceHorizontal = m_view->horizontalScrollBar();
    const QScrollBar* sourceVertical = m_view->verticalScrollBar();
    if (sourceHorizontal->maximum() <= sourceHorizontal->minimum()
        && sourceVertical->maximum() <= sourceVertical->minimum())
    {
        hide();
        return;
    }

    m_active = true;
    sync();
    if (sourceHorizontal->maximum() > sourceHorizontal->minimum())
    {
        animateOverlayScrollBar(m_horizontalScrollBar, m_horizontalFadeAnimation, 1.0);
    }
    if (sourceVertical->maximum() > sourceVertical->minimum())
    {
        animateOverlayScrollBar(m_verticalScrollBar, m_verticalFadeAnimation, 1.0);
    }
    m_hideTimer->start(kOverlayScrollBarHideDelayMs);
}

void ImageOverlayScrollBarController::hide()
{
    m_active = false;
    m_hideTimer->stop();
    animateOverlayScrollBar(m_horizontalScrollBar, m_horizontalFadeAnimation, 0.0);
    animateOverlayScrollBar(m_verticalScrollBar, m_verticalFadeAnimation, 0.0);
}

void ImageOverlayScrollBarController::notifyViewportEntered()
{
    if (m_active)
    {
        m_hideTimer->start(kOverlayScrollBarHideDelayMs);
    }
}

void ImageOverlayScrollBarController::notifyViewportLeft()
{
    if (m_active)
    {
        m_hideTimer->start(kOverlayScrollBarViewportLeaveHideDelayMs);
    }
}

void ImageOverlayScrollBarController::updateGeometry()
{
    const QSize viewportSize = m_view->viewport()->size();
    // Derive need from the source ranges, not isVisible(): an ancestor can be
    // transiently hidden (e.g. an MDI maximize transition) while a resize
    // drives sync(), and setting geometry on a hidden bar is harmless.
    const QScrollBar* sourceHorizontal = m_view->horizontalScrollBar();
    const QScrollBar* sourceVertical = m_view->verticalScrollBar();
    const bool horizontalVisible = sourceHorizontal->maximum() > sourceHorizontal->minimum();
    const bool verticalVisible = sourceVertical->maximum() > sourceVertical->minimum();
    const int verticalReserve = verticalVisible ? kOverlayScrollBarThickness + kOverlayScrollBarInset : 0;
    const int horizontalReserve = horizontalVisible ? kOverlayScrollBarThickness + kOverlayScrollBarInset : 0;

    if (horizontalVisible)
    {
        const int width = std::max(0, viewportSize.width() - (kOverlayScrollBarInset * 2) - verticalReserve);
        m_horizontalScrollBar->setGeometry(kOverlayScrollBarInset,
                                           viewportSize.height() - kOverlayScrollBarThickness - kOverlayScrollBarInset,
                                           width,
                                           kOverlayScrollBarThickness);
        m_horizontalScrollBar->raise();
    }
    if (verticalVisible)
    {
        const int height = std::max(0, viewportSize.height() - (kOverlayScrollBarInset * 2) - horizontalReserve);
        m_verticalScrollBar->setGeometry(viewportSize.width() - kOverlayScrollBarThickness - kOverlayScrollBarInset,
                                         kOverlayScrollBarInset,
                                         kOverlayScrollBarThickness,
                                         height);
        m_verticalScrollBar->raise();
    }
}
