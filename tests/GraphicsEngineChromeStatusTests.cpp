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
#include <QtTest/QtTest>

namespace
{
const QString kSummary = QStringLiteral("1280x1024 Mono 8");
const QString kShortSummary = QStringLiteral("64x64");

// Width the production status row retains on top of the kept widgets' hints
// when telemetry is gone: the 12 px pointer reserve plus one 8 px gap per kept
// widget (summary, mode, view). Origin: kStatusPointerReservePx and
// kStatusWidgetGapPx in engine/chrome/GraphicsEngineChrome.cpp.
constexpr int kRetainedStatusOverheadPx = 12 + 3 * 8;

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

    void saveBubbleShowsProgressAndSuppressesSave()
    {
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());
        chrome.rebuildToolBar(GraphicsDisplayMode::Image2D, true, {});
        chrome.setSaveImageEnabled(true);
        window.show();
        chrome.statusBar()->setFixedWidth(900);
        QApplication::processEvents();

        auto* bubble = statusWidget(chrome, "EngineStatusSave");
        auto* spinner = statusWidget(chrome, "EngineStatusSaveSpinner");
        auto* text = chrome.statusBar()->findChild<QLabel*>("EngineStatusSaveText");
        QAction* action = saveAction(chrome);
        QVERIFY(bubble && spinner && text && action);
        QVERIFY(bubble->isHidden());
        QVERIFY(action->isEnabled());
        QCOMPARE(spinner->size(), QSize(16, 16));

        const QString path = QStringLiteral("/inspection/session-004/frame-000127.png");
        chrome.setSaveInProgress(path);
        QApplication::processEvents();
        QVERIFY(!bubble->isHidden());
        QCOMPARE(bubble->property("statusRole").toString(), QStringLiteral("save"));
        QCOMPARE(text->text(), QStringLiteral("Saving frame-000127.png…"));
        QCOMPARE(bubble->toolTip(), QStringLiteral("Saving to %1").arg(path));
        QCOMPARE(bubble->accessibleDescription(), QStringLiteral("Saving to %1").arg(path));
        QVERIFY(!action->isEnabled());
        auto* timer = spinner->findChild<QTimer*>();
        QVERIFY(timer);
        QCOMPARE(timer->interval(), 16);
        QCOMPARE(timer->timerType(), Qt::PreciseTimer);
        QVERIFY(timer->isActive());

        chrome.setSaveInProgress({});
        QApplication::processEvents();
        QVERIFY(bubble->isHidden());
        QVERIFY(action->isEnabled());
        QVERIFY(!timer->isActive());
    }

    void saveBubbleElidesLongFileNameAndHonorsDisabledAnimation()
    {
        NoAnimationStyle style;
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());
        chrome.setSaveImageEnabled(true);
        window.show();
        chrome.statusBar()->setFixedWidth(320);
        QApplication::processEvents();

        auto* bubble = statusWidget(chrome, "EngineStatusSave");
        auto* spinner = statusWidget(chrome, "EngineStatusSaveSpinner");
        auto* text = chrome.statusBar()->findChild<QLabel*>("EngineStatusSaveText");
        QVERIFY(bubble && spinner && text);
        spinner->setStyle(&style);
        const QString fileName = QStringLiteral("frame-000127mp-bayer-with-a-very-long-name-").repeated(4)
            + QStringLiteral(".png");
        const QString path = QStringLiteral("/inspection/session-004/") + fileName;
        chrome.setSaveInProgress(path);
        QApplication::processEvents();
        QVERIFY(!bubble->isHidden());
        QVERIFY2(text->text().contains(QChar(0x2026)), qPrintable(text->text()));
        QCOMPARE(bubble->toolTip(), QStringLiteral("Saving to %1").arg(path));
        auto* timer = spinner->findChild<QTimer*>();
        QVERIFY(timer);
        QVERIFY(!timer->isActive());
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

        chrome.setStatusTexts(QStringLiteral("Image"), QString(), kSummary, QString(),
                              QStringLiteral("42%"), QString());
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
        chrome.setStatusTexts(QStringLiteral("Image"), QString(), kSummary, QString(),
                              QString(), QString());
        QApplication::processEvents();
        QVERIFY(!label->isVisible());
        QVERIFY(!rightSpacer->isVisible());
        QVERIFY(!leftSpacer->isVisible());
        chrome.setStatusTexts(QStringLiteral("Image"), QString(), kSummary, QString(),
                              QStringLiteral("100%"), QString());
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

        chrome.setStatusTexts(QStringLiteral("Image"),
                              QString(),
                              kSummary,
                              QStringLiteral("X: 12345  Y: 12345  Z: 12345"),
                              QStringLiteral("100%"),
                              QStringLiteral("30 fps"));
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

        for (const char* name : {"EngineStatusFps", "EngineStatusPointer",
                                 "EngineStatusMode", "EngineStatusModeButton", "EngineStatusViewButton"})
        {
            QWidget* other = statusWidget(chrome, name);
            QVERIFY2(!coveredBy(label, other),
                     qPrintable(QStringLiteral("summary is covered by %1").arg(QString::fromLatin1(name))));
        }
    }

    void moderatelyNarrowBarDropsPointerBeforeControls_data()
    {
        QTest::addColumn<bool>("largeFont");
        QTest::newRow("app font") << false;
        // The installed font decides every chip's hint, so the derived pressure
        // width must also hold when the metrics scale away from the local font.
        QTest::newRow("large font") << true;
    }

    void moderatelyNarrowBarDropsPointerBeforeControls()
    {
        QFETCH(bool, largeFont);

        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());
        chrome.updateModeAvailability(true, true, false, false);
        if (largeFont)
        {
            QFont barFont = chrome.statusBar()->font();
            if (barFont.pointSizeF() > 0.0)
            {
                barFont.setPointSizeF(barFont.pointSizeF() * 2.0);
            }
            else if (barFont.pixelSize() > 0)
            {
                barFont.setPixelSize(barFont.pixelSize() * 2);
            }
            else
            {
                // Unresolved inherited size: double the actually resolved glyph
                // height so the row still runs with enlarged metrics.
                barFont.setPixelSize(QFontMetrics(barFont).height() * 2);
            }
            chrome.statusBar()->setFont(barFont);
        }

        chrome.setStatusTexts(QStringLiteral("Image"),
                              QStringLiteral("Mono 8"),
                              kSummary,
                              QStringLiteral("X: 12345  Y: 12345  Z: 12345"),
                              QStringLiteral("100%"),
                              QStringLiteral("30 fps"));
        window.show();
        QApplication::processEvents();

        QLabel* label = summaryLabel(chrome);
        QWidget* pointer = statusWidget(chrome, "EngineStatusPointer");
        QWidget* fps = statusWidget(chrome, "EngineStatusFps");
        QWidget* mode = statusWidget(chrome, "EngineStatusModeButton");
        QWidget* view = statusWidget(chrome, "EngineStatusViewButton");
        QVERIFY(label != nullptr && pointer != nullptr && fps != nullptr
                && mode != nullptr && view != nullptr);

        // Give the higher-priority chips room and leave no slot for coordinates.
        const int barChrome = chrome.statusBar()->width() - chrome.statusBar()->contentsRect().width();
        const int keptWidth = label->sizeHint().width() + mode->sizeHint().width()
            + view->sizeHint().width() + fps->sizeHint().width();
        chrome.statusBar()->setFixedWidth(keptWidth + kRetainedStatusOverheadPx + 2 * 8 + barChrome);
        QApplication::processEvents();

        QVERIFY2(!pointer->isVisible(), "the coordinate readout is dropped before the live controls");
        QVERIFY2(mode->isVisible(), "the display-mode control stays visible");
        QVERIFY2(view->isVisible(), "the color-view control stays visible");
        QVERIFY2(label->width() >= label->fontMetrics().horizontalAdvance(kSummary),
                 "the summary keeps its full text");
        QVERIFY(!coveredBy(label, mode));
        QVERIFY(!coveredBy(label, view));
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
            chrome.setStatusTexts(QStringLiteral("Image"), QStringLiteral("Mono 8"), kSummary,
                                  QString(), QString(), QString());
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

    void pointerChangesKeepStatusGeometry_data()
    {
        QTest::addColumn<bool>("constrained");
        QTest::newRow("wide") << false;
        QTest::newRow("threshold") << true;
    }

    void pointerChangesKeepStatusGeometry()
    {
        QFETCH(bool, constrained);
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setStatusBar(chrome.statusBar());
        auto* content = new QWidget(&window);
        window.setCentralWidget(content);
        chrome.updateModeAvailability(true, false, false, false);
        const auto setReadout = [&](const QString& readout) {
            chrome.setStatusTexts(QStringLiteral("Image"), QStringLiteral("RGB"), kSummary,
                                  readout, QStringLiteral("100%"), QStringLiteral("60 fps"));
        };
        const QString shortReadout = QStringLiteral("X9 Y9 | Mono 9");
        const QString longReadout = QStringLiteral("X16383 Y8191 | Mono -1.2345678e+38");
        setReadout(shortReadout);
        window.resize(1000, 350);
        window.show();
        QTest::qWait(100);

        auto* pointer = statusWidget(chrome, "EngineStatusPointer");
        auto* summary = summaryLabel(chrome);
        QVERIFY(pointer && summary);
        if (constrained)
        {
            int threshold = 12 + chrome.statusBar()->width() - chrome.statusBar()->contentsRect().width();
            for (const char* name : {"EngineStatusMode", "EngineStatusViewButton",
                                     "EngineStatusSummary", "EngineStatusPointer",
                                     "EngineStatusFps"})
                threshold += statusWidget(chrome, name)->sizeHint().width() + 8;
            chrome.statusBar()->setFixedWidth(threshold);
            QTest::qWait(100);
        }
        QVERIFY(pointer->isVisible());
        setReadout(longReadout);
        QTest::qWait(20);
        setReadout(shortReadout);
        QTest::qWait(20);
        const QRect pointerGeometry = pointer->geometry();
        const QRect contentGeometry = content->geometry();
        const QRect summaryGeometry = summary->geometry();
        StatusEvents barEvents, contentEvents, pointerEvents, windowEvents;
        chrome.statusBar()->installEventFilter(&barEvents);
        content->installEventFilter(&contentEvents);
        pointer->installEventFilter(&pointerEvents);
        window.installEventFilter(&windowEvents);

        bool stable = true;
        for (int i = 0; i < 20; ++i)
        {
            setReadout(i % 2 == 0 ? longReadout : shortReadout);
            QApplication::processEvents();
            stable &= pointer->isVisible() && pointer->geometry() == pointerGeometry
                && content->geometry() == contentGeometry && summary->geometry() == summaryGeometry;
        }
        qInfo("20 readouts: bar layouts=%d host layouts=%d pointer resizes=%d "
              "content resizes=%d pointer paints=%d content paints=%d window updates=%d",
              barEvents.layouts, windowEvents.layouts, pointerEvents.resizes,
              contentEvents.resizes, pointerEvents.paints, contentEvents.paints, windowEvents.updates);
        QCOMPARE(pointer->toolTip(), shortReadout);
        const int paints = pointerEvents.paints;
        chrome.setPointerStatusText(shortReadout);
        QApplication::processEvents();
        QCOMPARE(pointerEvents.paints, paints);
        QVERIFY(stable);
        QCOMPARE(barEvents.layouts, 0);
        QCOMPARE(windowEvents.layouts, 0);
    }

    void pointerReservationAdaptsToStructuralChanges()
    {
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setStatusBar(chrome.statusBar());
        window.resize(1800, 300);
        window.show();
        const QString fullText = QStringLiteral("X-0.0000012345mm Y-0.0098765mm | Range -1.234567e+20mm");
        chrome.setPointerStatusText(fullText);
        auto* pointer = statusWidget(chrome, "EngineStatusPointer");
        QVERIFY(pointer);
        QTRY_VERIFY(pointer->isVisible());
        const int imageWidth = pointer->sizeHint().width();
        chrome.syncCheckedMode(GraphicsDisplayMode::Range2D);
        QVERIFY(pointer->sizeHint().width() > imageWidth);
        const int rangeWidth = pointer->sizeHint().width();

        QFont large = pointer->font();
        large.setPixelSize(24);
        pointer->setFont(large);
        QTRY_VERIFY(pointer->sizeHint().width() > rangeWidth);
        const int padding = pointer->contentsMargins().left();
        pointer->setStyleSheet(QStringLiteral("QLabel#EngineStatusPointer {padding: 0 16px; border: 1px solid gray;}"));
        QTRY_VERIFY(pointer->contentsMargins().left() > padding);
        QCOMPARE(pointer->toolTip(), fullText);
        QCOMPARE(pointer->accessibleName(), fullText);

        chrome.statusBar()->setFixedWidth(100);
        QTRY_VERIFY(pointer->isHidden());
        chrome.statusBar()->setFixedWidth(1800);
        QTRY_VERIFY(pointer->isVisible());
        chrome.setPointerStatusText({});
        QTRY_VERIFY(pointer->isHidden());
        QVERIFY(pointer->toolTip().isEmpty());
    }

    void mediumBarKeepsPointerReadout_data()
    {
        QTest::addColumn<int>("mode");
        QTest::addColumn<QString>("ordinary");
        QTest::addColumn<QString>("longReadout");
        QTest::newRow("range") << int(GraphicsDisplayMode::Range2D)
            << QStringLiteral("X12.345 mm Y-3.456 mm | Range 123.456 mm")
            << QStringLiteral("X-1.2345678e+38 mm Y-9.8765432e-38 mm | Range -1.2345678e+38 mm");
        QTest::newRow("point-cloud") << int(GraphicsDisplayMode::PointCloud3D)
            << QStringLiteral("Point 123456  X 12.345  Y -3.456  Z 123.456  S 0.512")
            << QStringLiteral("Point 123456789012  X -123456.789  Y -234567.890  Z -345678.901  RGB [255, 255, 255]");
    }

    void mediumBarKeepsPointerReadout()
    {
        QFETCH(int, mode);
        QFETCH(QString, ordinary);
        QFETCH(QString, longReadout);
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setStatusBar(chrome.statusBar());
        chrome.updateModeAvailability(true, true, false, true);
        chrome.syncCheckedMode(static_cast<GraphicsDisplayMode>(mode));
        chrome.setStatusTexts(QStringLiteral("Point Cloud"), QStringLiteral("Range"),
                              kSummary, ordinary, QStringLiteral("100%"), QStringLiteral("60 fps"));
        window.resize(1000, 300);
        window.show();

        auto* pointer = statusWidget(chrome, "EngineStatusPointer");
        auto* summary = summaryLabel(chrome);
        QVERIFY(pointer && summary);
        QTest::qWait(30);
        int occupied = chrome.statusBar()->width() - chrome.statusBar()->contentsRect().width() + 12;
        for (const char* name : {"EngineStatusSummary", "EngineStatusModeButton", "EngineStatusViewButton",
                                 "EngineStatusFps"})
            occupied += statusWidget(chrome, name)->sizeHint().width() + 8;
        const int padding = pointer->width() - pointer->contentsRect().width();
        // Provide enough room for normal telemetry, while the wide sample needs elision.
        chrome.statusBar()->setFixedWidth(occupied + 16 + padding + pointer->fontMetrics().horizontalAdvance(ordinary));
        QTRY_VERIFY(pointer->isVisible());
        QTRY_COMPARE(pointer->fontMetrics().elidedText(ordinary, Qt::ElideRight, pointer->contentsRect().width()),
                     ordinary);
        // Drain the resize-triggered layout before observing the sample update.
        QTest::qWait(30);
        QVERIFY(!coveredBy(summary, pointer));
        const QRect before = pointer->geometry();
        StatusEvents events;
        chrome.statusBar()->installEventFilter(&events);
        chrome.setPointerStatusText(longReadout);
        QApplication::processEvents();
        QCOMPARE(pointer->geometry(), before);
        QCOMPARE(events.layouts, 0);
        const QString displayed = pointer->fontMetrics().elidedText(longReadout, Qt::ElideRight,
                                                                    pointer->contentsRect().width());
        QVERIFY(displayed.endsWith(QChar(0x2026)));
        QVERIFY(displayed.startsWith(longReadout.section(QLatin1Char(' '), 0, 0)));
        chrome.statusBar()->setFixedWidth(1600);
        QTRY_COMPARE(pointer->fontMetrics().elidedText(longReadout, Qt::ElideRight,
                                                        pointer->contentsRect().width()), longReadout);
    }

    void shorterSummaryReleasesItsReservation()
    {
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());

        chrome.setStatusTexts(QString(), QString(), kSummary, QString(), QString(), QString());
        window.show();
        chrome.statusBar()->setFixedWidth(900);
        QApplication::processEvents();
        QLabel* label = summaryLabel(chrome);
        QVERIFY(label != nullptr);
        const int longWidth = label->width();
        QVERIFY(longWidth > label->fontMetrics().horizontalAdvance(kShortSummary));

        chrome.setStatusTexts(QString(), QString(), kShortSummary, QString(), QString(), QString());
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
        // Resources: a horizontal padding and a border are enough to exercise
        // QLabel's styled size-hint cache.
        chrome.statusBar()->setStyleSheet(QStringLiteral(
            "QLabel#EngineStatusSummary { border: 1px solid gray; padding: 0 7px; }"));
        const QString longSummary = graphicsEngineImageSizeSummary(QSize(4096, 2160));
        const QString shortSummary = graphicsEngineImageSizeSummary(QSize(512, 542));

        chrome.setStatusTexts(QStringLiteral("Image"),
                              QStringLiteral("RGB"),
                              longSummary,
                              QStringLiteral("X: 12  Y: 34"),
                              QStringLiteral("100%"),
                              QStringLiteral("60 fps"));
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
        const bool pointerBefore = statusWidget(chrome, "EngineStatusPointer")->isVisible();

        chrome.setStatusTexts(QStringLiteral("Image"),
                              QStringLiteral("RGB"),
                              shortSummary,
                              QStringLiteral("X: 12  Y: 34"),
                              QStringLiteral("100%"),
                              QStringLiteral("59 fps"));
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
        // Telemetry visibility follows the available width: freeing space may
        // bring the pointer back, but never hides a chip that was shown.
        QVERIFY2(!pointerBefore || statusWidget(chrome, "EngineStatusPointer")->isVisible(),
                 "freeing summary width never hides the pointer readout");

        chrome.setStatusTexts(QStringLiteral("Image"),
                              QStringLiteral("RGB"),
                              longSummary,
                              QStringLiteral("X: 12  Y: 34"),
                              QStringLiteral("100%"),
                              QStringLiteral("58 fps"));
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

        chrome.setStatusTexts(QString(), QString(), kSummary, QString(), QString(), QString());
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
        auto* settings = new QWidget(&host);
        auto* sources = new QWidget(&host);
        const GraphicsEngineFrame frame = composeGraphicsEngineFrame(&host, &chrome, analysis, settings, sources);

        QCOMPARE(host.layout(), frame.rootLayout);
        QCOMPARE(frame.rootLayout->count(), 4);
        QCOMPARE(frame.rootLayout->itemAt(0)->widget(), chrome.toolBar());
        QCOMPARE(frame.rootLayout->itemAt(1)->widget(), frame.contentSplitter);
        QCOMPARE(frame.rootLayout->itemAt(2)->widget(), sources);
        QCOMPARE(frame.rootLayout->itemAt(3)->widget(), chrome.statusBar());
        QCOMPARE(frame.rootLayout->stretch(1), 1);
        QCOMPARE(frame.contentSplitter->widget(0), frame.viewSplitter);
        QCOMPARE(frame.contentSplitter->widget(1), settings);
        QVERIFY(frame.contentSplitter->isCollapsible(1));
        QCOMPARE(frame.viewSplitter->widget(0), frame.backendHost);
        QCOMPARE(frame.viewSplitter->widget(1), analysis);
        QVERIFY(!frame.viewSplitter->isCollapsible(1));
        // The view keeps extra space and cannot collapse; optional panes stay at their size.
        // QSplitter::setStretchFactor stores the stretch in each pane's size policy.
        QCOMPARE(frame.contentSplitter->widget(0)->sizePolicy().horizontalStretch(), 1);
        QCOMPARE(frame.contentSplitter->widget(1)->sizePolicy().horizontalStretch(), 0);
        QVERIFY(!frame.contentSplitter->isCollapsible(0));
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
        const GraphicsEngineFrame frame = composeGraphicsEngineFrame(&host, &chrome, nullptr, nullptr, nullptr);

        QCOMPARE(frame.rootLayout->count(), 3);
        QCOMPARE(frame.rootLayout->itemAt(2)->widget(), chrome.statusBar());
        QCOMPARE(frame.contentSplitter->count(), 1);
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
        composeGraphicsEngineFrame(&host, &chrome, nullptr, nullptr, nullptr);
        host.show();

        setGraphicsEngineChromeVisible(&chrome, false);
        QVERIFY(chrome.toolBar()->isHidden());
        QVERIFY(chrome.statusBar()->isHidden());
        setGraphicsEngineChromeVisible(&chrome, true);
        QVERIFY(!chrome.toolBar()->isHidden());
        QVERIFY(!chrome.statusBar()->isHidden());
    }
};

QTEST_MAIN(GraphicsEngineChromeStatusTests)

#include "GraphicsEngineChromeStatusTests.moc"
