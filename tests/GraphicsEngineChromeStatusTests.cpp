#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/chrome/GraphicsEngineFrame.h"
#include "engine/backends/MultiSourceImageBackend.h"

#include <QAction>
#include <QFont>
#include <QFontMetrics>
#include <QLabel>
#include <QMainWindow>
#include <QProxyStyle>
#include <QSlider>
#include <QSplitter>
#include <QStackedLayout>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <QWidgetAction>
#include <QSignalSpy>
#include <QtTest/QtTest>

namespace
{
const QString kSummary = QStringLiteral("1280x1024 Mono 8");
const QString kShortSummary = QStringLiteral("64x64");

// Width the production status row retains on top of the kept widgets' hints:
// one 8 px gap per kept widget (summary, mode, view). Origin:
// kStatusWidgetGapPx in engine/chrome/GraphicsEngineChrome.cpp.
constexpr int kRetainedStatusOverheadPx = 3 * 8;

[[nodiscard]] QLabel* summaryLabel(GraphicsEngineChrome& chrome)
{
    return chrome.statusBar()->findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
}

[[nodiscard]] QWidget* statusWidget(GraphicsEngineChrome& chrome, const char* objectName)
{
    return chrome.statusBar()->findChild<QWidget*>(QString::fromLatin1(objectName));
}

[[nodiscard]] bool coveredBy(const QWidget* summary, const QWidget* other)
{
    return other != nullptr && other->isVisible() && summary->geometry().intersects(other->geometry());
}

[[nodiscard]] QAction* saveAction(GraphicsEngineChrome& chrome)
{
    for (QAction* action : chrome.toolBar()->actions())
        if (action && action->text() == QStringLiteral("Save")) return action;
    return nullptr;
}

[[nodiscard]] QAction* settingsAction(GraphicsEngineChrome& chrome)
{
    for (QAction* action : chrome.toolBar()->actions())
        if (action && action->text() == QStringLiteral("Settings")) return action;
    for (QAction* action : chrome.toolBar()->findChildren<QAction*>())
        if (action && action->text() == QStringLiteral("Settings")) return action;
    return nullptr;
}

class StatusEvents final : public QObject
{
public:
    int layouts = 0;
    int resizes = 0;
    int paints = 0;
    int updates = 0;

    bool eventFilter(QObject*, QEvent* event) override
    {
        switch (event->type())
        {
        case QEvent::LayoutRequest: ++layouts; break;
        case QEvent::Resize: ++resizes; break;
        case QEvent::Paint: ++paints; break;
        case QEvent::UpdateRequest: ++updates; break;
        default: break;
        }
        return false;
    }
};

class NoAnimationStyle final : public QProxyStyle
{
public:
    int styleHint(StyleHint hint, const QStyleOption* option = nullptr, const QWidget* widget = nullptr,
                  QStyleHintReturn* returnData = nullptr) const override
    {
        if (hint == QStyle::SH_Widget_Animation_Duration) return 0;
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }
};
}

class GraphicsEngineChromeStatusTests final : public QObject
{
    Q_OBJECT

private slots:
    void monoShiftRowDeclaresHeaderRole()
    {
        QWidget host;
        GraphicsEngineChrome chrome(&host);
        ImageColorView view;
        view.monoSourceBits = 12;
        view.monoWindowBits = 8;
        chrome.updateColorViewMenu(ColorLayerModel::Mono, view, true);
        auto* slider = chrome.statusBar()->findChild<QSlider*>(QStringLiteral("GraphicsColorMonoShift"));
        QVERIFY(slider);
        auto* row = slider->parentWidget();
        QVERIFY(row && row->layout());
        QCOMPARE(row->layout()->property("layoutRole").toString(), QStringLiteral("header"));
    }



    void toolbarZoomLabelSitsBetweenZoomActions()
    {
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());
        window.addToolBar(chrome.toolBar());

        auto* zoomOut = new QAction(QStringLiteral("Zoom Out"), &window);
        auto* zoomIn = new QAction(QStringLiteral("Zoom In"), &window);
        auto* original = new QAction(QStringLiteral("Original"), &window);
        auto* fit = new QAction(QStringLiteral("Fit"), &window);
        chrome.rebuildToolBar(GraphicsDisplayMode::Image2D, true, {zoomOut, zoomIn, original, fit});
        window.show();
        QApplication::processEvents();

        chrome.setStatusTexts(QStringLiteral("Image"), QString(), kSummary, QStringLiteral("42%"), QString());
        QApplication::processEvents();

        auto* label = chrome.toolBar()->findChild<QLabel*>(QStringLiteral("EngineToolbarZoom"));
        QVERIFY(label != nullptr);
        QCOMPARE(label->text(), QStringLiteral("42%"));
        QCOMPARE(label->alignment(), Qt::AlignCenter);
        QCOMPARE(label->focusPolicy(), Qt::NoFocus);
        QVERIFY2(label->minimumWidth()
                     >= label->fontMetrics().horizontalAdvance(QStringLiteral("999%")),
                 "the reserved width covers three-digit zoom readouts");
        QVERIFY(label->isVisible());
        QVERIFY(chrome.statusBar()->findChild<QWidget*>(QStringLiteral("EngineToolbarZoom")) == nullptr);
        QVERIFY(chrome.statusBar()->findChild<QWidget*>(QStringLiteral("EngineStatusZoom")) == nullptr);

        // Zoom-out, the readout, and zoom-in form one segmented cluster that
        // borrows the backend actions; the pair is not added standalone.
        auto* cluster = chrome.toolBar()->findChild<QWidget*>(QStringLiteral("EngineToolbarZoomCluster"));
        QVERIFY(cluster != nullptr);
        auto* zoomOutButton = chrome.toolBar()->findChild<QToolButton*>(
            QStringLiteral("EngineToolbarZoomOut"));
        auto* zoomInButton = chrome.toolBar()->findChild<QToolButton*>(
            QStringLiteral("EngineToolbarZoomIn"));
        QVERIFY(zoomOutButton != nullptr && zoomInButton != nullptr);
        QCOMPARE(zoomOutButton->defaultAction(), zoomOut);
        QCOMPARE(zoomInButton->defaultAction(), zoomIn);
        QCOMPARE(zoomOutButton->toolButtonStyle(), Qt::ToolButtonTextOnly);
        QCOMPARE(zoomInButton->toolButtonStyle(), Qt::ToolButtonTextOnly);
        QCOMPARE(zoomOutButton->text(), QStringLiteral("−"));
        QCOMPARE(zoomInButton->text(), QStringLiteral("+"));
        QCOMPARE(label->parentWidget(), cluster);

        const QList<QAction*> actions = chrome.toolBar()->actions();
        QAction* zoomWidgetAction = nullptr;
        for (QAction* action : actions)
        {
            if (auto* widgetAction = qobject_cast<QWidgetAction*>(action);
                widgetAction != nullptr && widgetAction->defaultWidget() == cluster)
            {
                zoomWidgetAction = widgetAction;
            }
        }
        QVERIFY(zoomWidgetAction != nullptr);
        QVERIFY(actions.indexOf(zoomOut) < 0 && actions.indexOf(zoomIn) < 0);
        QVERIFY(actions.indexOf(zoomWidgetAction) >= 0
                && actions.indexOf(zoomWidgetAction) < actions.indexOf(original));

        // An invisible spacer between cluster and original widens that gap
        // to match the original-to-fit gap rhythm.
        QAction* spacerAction = nullptr;
        for (QAction* action : actions)
        {
            if (auto* widgetAction = qobject_cast<QWidgetAction*>(action);
                widgetAction != nullptr && widgetAction->defaultWidget() != nullptr
                && widgetAction->defaultWidget()->objectName()
                    == QStringLiteral("EngineToolbarZoomSpacer"))
            {
                spacerAction = widgetAction;
            }
        }
        QVERIFY(spacerAction != nullptr);
        QVERIFY(actions.indexOf(zoomWidgetAction) < actions.indexOf(spacerAction)
                && actions.indexOf(spacerAction) < actions.indexOf(original));

        // A matching spacer widens the cluster's left outer gap as well.
        QAction* leftSpacerAction = nullptr;
        for (QAction* action : actions)
        {
            if (auto* widgetAction = qobject_cast<QWidgetAction*>(action);
                widgetAction != nullptr && widgetAction->defaultWidget() != nullptr
                && widgetAction->defaultWidget()->objectName()
                    == QStringLiteral("EngineToolbarZoomLeftSpacer"))
            {
                leftSpacerAction = widgetAction;
            }
        }
        QVERIFY(leftSpacerAction != nullptr);
        QVERIFY(actions.indexOf(leftSpacerAction) < actions.indexOf(zoomWidgetAction));

        // An empty readout leaves no gap in the toolbar cluster, spacers included.
        auto* rightSpacer = chrome.toolBar()->findChild<QWidget*>(
            QStringLiteral("EngineToolbarZoomSpacer"));
        auto* leftSpacer = chrome.toolBar()->findChild<QWidget*>(
            QStringLiteral("EngineToolbarZoomLeftSpacer"));
        QVERIFY(rightSpacer != nullptr && leftSpacer != nullptr);
        chrome.setStatusTexts(QStringLiteral("Image"), QString(), kSummary, QString(), QString());
        QApplication::processEvents();
        QVERIFY(!label->isVisible());
        QVERIFY(!rightSpacer->isVisible());
        QVERIFY(!leftSpacer->isVisible());
        chrome.setStatusTexts(QStringLiteral("Image"), QString(), kSummary, QStringLiteral("100%"), QString());
        QApplication::processEvents();
        QVERIFY(label->isVisible());
        QVERIFY(rightSpacer->isVisible());
        QVERIFY(leftSpacer->isVisible());
        QCOMPARE(label->text(), QStringLiteral("100%"));

        // 3D toolbars keep their actions without a zoom slot.
        chrome.rebuildToolBar(GraphicsDisplayMode::Surface3D, true, {zoomIn, zoomOut});
        QApplication::processEvents();
        for (QAction* action : chrome.toolBar()->actions())
        {
            auto* widgetAction = qobject_cast<QWidgetAction*>(action);
            QVERIFY(widgetAction == nullptr || widgetAction->defaultWidget() != cluster);
        }
    }

    void narrowStatusBarKeepsFullSummaryUncovered()
    {
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());

        chrome.setStatusTexts(QStringLiteral("Image"), QString(), kSummary, QStringLiteral("100%"), QStringLiteral("30 fps"));
        window.show();
        chrome.statusBar()->setFixedWidth(150);
        QApplication::processEvents();

        QLabel* label = summaryLabel(chrome);
        QVERIFY(label != nullptr);
        QCOMPARE(label->text(), kSummary);
        QCOMPARE(label->toolTip(), kSummary);
        QVERIFY(label->isVisible());

        const int needed = label->fontMetrics().horizontalAdvance(kSummary);
        QVERIFY2(label->width() >= needed,
                 qPrintable(QStringLiteral("summary width %1 is below text advance %2")
                                .arg(label->width())
                                .arg(needed)));

        for (const char* name : {"EngineStatusFps",
                                 "EngineStatusMode", "EngineStatusModeButton", "EngineStatusViewButton"})
        {
            QWidget* other = statusWidget(chrome, name);
            QVERIFY2(!coveredBy(label, other),
                     qPrintable(QStringLiteral("summary is covered by %1").arg(QString::fromLatin1(name))));
        }
    }

    void modeWidgetVisibilityIgnoresUpdateOrder_data()
    {
        QTest::addColumn<bool>("availabilityFirst");
        QTest::addColumn<bool>("twoModes");
        QTest::addColumn<int>("barWidth");
        QTest::addColumn<bool>("expectVisible");
        // A bar too narrow for summary + mode + view sacrifices the mode widget however it is updated.
        QTest::newRow("narrow label availability-first") << true << false << 60 << false;
        QTest::newRow("narrow label texts-first") << false << false << 60 << false;
        QTest::newRow("narrow button availability-first") << true << true << 60 << false;
        QTest::newRow("narrow button texts-first") << false << true << 60 << false;
        // A wide bar keeps it in both orders.
        QTest::newRow("wide label availability-first") << true << false << 900 << true;
        QTest::newRow("wide label texts-first") << false << false << 900 << true;
        QTest::newRow("wide button availability-first") << true << true << 900 << true;
        QTest::newRow("wide button texts-first") << false << true << 900 << true;
    }

    void modeWidgetVisibilityIgnoresUpdateOrder()
    {
        QFETCH(bool, availabilityFirst);
        QFETCH(bool, twoModes);
        QFETCH(int, barWidth);
        QFETCH(bool, expectVisible);

        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());
        window.show();
        chrome.statusBar()->setFixedWidth(barWidth);
        QApplication::processEvents();

        const auto updateAvailability = [&]() { chrome.updateModeAvailability(true, twoModes, false, false); };
        const auto updateTexts = [&]()
        {
            chrome.setStatusTexts(QStringLiteral("Image"), QStringLiteral("Mono 8"), kSummary, QString(), QString());
        };
        if (availabilityFirst)
        {
            updateAvailability();
            updateTexts();
        }
        else
        {
            updateTexts();
            updateAvailability();
        }

        QWidget* mode = statusWidget(chrome, twoModes ? "EngineStatusModeButton" : "EngineStatusMode");
        QWidget* unused = statusWidget(chrome, twoModes ? "EngineStatusMode" : "EngineStatusModeButton");
        QVERIFY(mode != nullptr && unused != nullptr);
        QVERIFY2(unused->isHidden(), "the widget of the other mode style is never shown");
        QCOMPARE(!mode->isHidden(), expectVisible);
    }

    void shorterSummaryReleasesItsReservation()
    {
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());

        chrome.setStatusTexts(QString(), QString(), kSummary, QString(), QString());
        window.show();
        chrome.statusBar()->setFixedWidth(900);
        QApplication::processEvents();
        QLabel* label = summaryLabel(chrome);
        QVERIFY(label != nullptr);
        const int longWidth = label->width();
        QVERIFY(longWidth > label->fontMetrics().horizontalAdvance(kShortSummary));

        chrome.setStatusTexts(QString(), QString(), kShortSummary, QString(), QString());
        QApplication::processEvents();
        QCOMPARE(label->text(), kShortSummary);
        const int shortAdvance = label->fontMetrics().horizontalAdvance(kShortSummary);
        QVERIFY2(label->width() <= shortAdvance + 2,
                 qPrintable(QStringLiteral("summary stayed at %1 px after shrinking to %2 (advance %3)")
                                .arg(label->width())
                                .arg(kShortSummary)
                                .arg(shortAdvance)));
        QVERIFY(label->width() < longWidth);
    }

    void styledSummaryTracksTextWidthAcrossChanges()
    {
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());
        // Mirror the status-chip rule from the theme without depending on
        // DesignSystem: a horizontal padding and a border are enough to exercise
        // QLabel's styled size-hint cache.
        chrome.statusBar()->setStyleSheet(QStringLiteral(
            "QLabel#EngineStatusSummary { border: 1px solid gray; padding: 0 7px; }"));
        const QString longSummary = graphicsEngineImageSizeSummary(QSize(4096, 2160));
        const QString shortSummary = graphicsEngineImageSizeSummary(QSize(512, 542));

        chrome.setStatusTexts(QStringLiteral("Image"), QStringLiteral("RGB"), longSummary, QStringLiteral("100%"), QStringLiteral("60 fps"));
        window.show();
        // Do not fix the bar width: a resize-driven relayout happens to
        // recompute the label's hint and would hide the width latch.
        QApplication::processEvents();
        QLabel* label = summaryLabel(chrome);
        QVERIFY(label != nullptr);
        const int longWidth = label->width();
        QVERIFY2(longWidth >= label->sizeHint().width() - 2,
                 "the long summary starts at its natural width");
        const bool viewBefore = statusWidget(chrome, "EngineStatusViewButton")->isVisible();

        chrome.setStatusTexts(QStringLiteral("Image"), QStringLiteral("RGB"), shortSummary, QStringLiteral("100%"), QStringLiteral("59 fps"));
        QApplication::processEvents();
        QCOMPARE(label->text(), shortSummary);
        QVERIFY2(label->width() < longWidth,
                 qPrintable(QStringLiteral("styled summary stayed at %1 px after shrinking (was %2)")
                                .arg(label->width()).arg(longWidth)));
        QVERIFY2(label->minimumSizeHint().width() == label->sizeHint().width(),
                 qPrintable(QStringLiteral("reservation %1 does not match natural width %2")
                                .arg(label->minimumSizeHint().width()).arg(label->sizeHint().width())));
        QVERIFY2(label->width() >= label->sizeHint().width() - 2,
                 "the short summary is not clipped");
        QCOMPARE(statusWidget(chrome, "EngineStatusViewButton")->isVisible(), viewBefore);

        chrome.setStatusTexts(QStringLiteral("Image"), QStringLiteral("RGB"), longSummary, QStringLiteral("100%"), QStringLiteral("58 fps"));
        QApplication::processEvents();
        QCOMPARE(label->text(), longSummary);
        QVERIFY2(label->width() >= label->sizeHint().width() - 2,
                 "growing back from a short summary never clips the text");
    }

    void wideStatusBarDoesNotStretchSummary()
    {
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());

        chrome.setStatusTexts(QString(), QString(), kSummary, QString(), QString());
        window.show();
        chrome.statusBar()->setFixedWidth(900);
        QApplication::processEvents();

        QLabel* label = summaryLabel(chrome);
        QVERIFY(label != nullptr);
        QVERIFY2(label->width() <= label->sizeHint().width() + 2,
                 qPrintable(QStringLiteral("summary width %1 exceeds its size hint %2")
                                .arg(label->width())
                                .arg(label->sizeHint().width())));
    }
    void frameComposesChromeAroundViewWithSemanticFlushLayouts()
    {
        QWidget host;
        GraphicsEngineChrome chrome(&host);
        auto* analysis = new QWidget(&host);
        auto* sources = new QWidget(&host);
        const GraphicsEngineFrame frame = composeGraphicsEngineFrame(&host, &chrome, analysis, sources);

        QCOMPARE(host.layout(), frame.rootLayout);
        QCOMPARE(frame.rootLayout->count(), 4);
        QCOMPARE(frame.rootLayout->itemAt(0)->widget(), chrome.toolBar());
        QCOMPARE(frame.rootLayout->itemAt(1)->widget(), frame.viewSplitter);
        QCOMPARE(frame.rootLayout->itemAt(2)->widget(), sources);
        QCOMPARE(frame.rootLayout->itemAt(3)->widget(), chrome.statusBar());
        QCOMPARE(frame.rootLayout->stretch(1), 1);
        QCOMPARE(frame.viewSplitter->widget(0), frame.backendHost);
        QCOMPARE(frame.viewSplitter->widget(1), analysis);
        QVERIFY(!frame.viewSplitter->isCollapsible(1));
        // The view keeps extra space and cannot collapse; optional panes stay at their size.
        // QSplitter::setStretchFactor stores the stretch in each pane's size policy.
        QCOMPARE(frame.viewSplitter->widget(0)->sizePolicy().verticalStretch(), 1);
        QCOMPARE(frame.viewSplitter->widget(1)->sizePolicy().verticalStretch(), 0);
        QVERIFY(!frame.viewSplitter->isCollapsible(0));
        QCOMPARE(frame.backendHost->layout(), frame.backendStack);
        // Metrics belong to the theme: the frame declares intent only.
        QCOMPARE(frame.rootLayout->property("layoutRole").toString(), QStringLiteral("flush"));
        // The backend stack is a transparent wrapper; its geometry does not depend on a theme.
        QCOMPARE(frame.backendStack->contentsMargins(), QMargins(0, 0, 0, 0));
    }

    void frameOmitsAbsentOptionalPanes()
    {
        QWidget host;
        GraphicsEngineChrome chrome(&host);
        const GraphicsEngineFrame frame = composeGraphicsEngineFrame(&host, &chrome, nullptr, nullptr);

        QCOMPARE(frame.rootLayout->count(), 3);
        QCOMPARE(frame.rootLayout->itemAt(1)->widget(), frame.viewSplitter);
        QCOMPARE(frame.rootLayout->itemAt(2)->widget(), chrome.statusBar());
        QCOMPARE(frame.viewSplitter->count(), 1);
    }

    void imageSourceCompositionsDeclareFlushRole()
    {
        MultiSourceImageBackend backend;
        backend.setSources({{QStringLiteral("camera"), QStringLiteral("Camera")},
                            {QStringLiteral("processed"), QStringLiteral("Processed")}});
        // The theme owns these compositions' metrics; a fixed C++ margin would bypass it.
        for (const char* name : {"GraphicsSourceRootLayout", "GraphicsSourceGridLayout"})
        {
            auto* layout = backend.findChild<QLayout*>(QString::fromLatin1(name));
            QVERIFY2(layout != nullptr, name);
            QCOMPARE(layout->property("layoutRole").toString(), QStringLiteral("flush"));
        }
        // The backend keeps its default source page in addition to the two named sources.
        const auto pages = backend.findChildren<QLayout*>(QStringLiteral("GraphicsSourcePageLayout"));
        QCOMPARE(pages.size(), 3);
        for (QLayout* page : pages)
        {
            QCOMPARE(page->property("layoutRole").toString(), QStringLiteral("flush"));
        }
    }

    void chromeVisibilityTogglesToolBarAndStatusBarTogether()
    {
        QWidget host;
        GraphicsEngineChrome chrome(&host);
        composeGraphicsEngineFrame(&host, &chrome, nullptr, nullptr);
        host.show();

        setGraphicsEngineChromeVisible(&chrome, false);
        QVERIFY(chrome.toolBar()->isHidden());
        QVERIFY(chrome.statusBar()->isHidden());
        setGraphicsEngineChromeVisible(&chrome, true);
        QVERIFY(!chrome.toolBar()->isHidden());
        QVERIFY(!chrome.statusBar()->isHidden());
    }

    void settingsActionIsNotCheckableAndEmitsSettingsRequested()
    {
        QWidget host;
        GraphicsEngineChrome chrome(&host);
        chrome.rebuildToolBar(GraphicsDisplayMode::Image2D, false, {});
        auto* action = settingsAction(chrome);
        QVERIFY(action != nullptr);
        QVERIFY(!action->isCheckable());
        QSignalSpy spy(&chrome, &GraphicsEngineChrome::settingsRequested);
        action->trigger();
        QCOMPARE(spy.count(), 1);
        QVERIFY(!action->isChecked());
    }
};

QTEST_MAIN(GraphicsEngineChromeStatusTests)

#include "GraphicsEngineChromeStatusTests.moc"
