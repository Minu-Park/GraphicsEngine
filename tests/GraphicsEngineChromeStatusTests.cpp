#include "engine/chrome/GraphicsEngineChrome.h"

#include <QLabel>
#include <QMainWindow>
#include <QStatusBar>
#include <QWidget>
#include <QtTest/QtTest>

namespace
{
const QString kSummary = QStringLiteral("1280x1024 Mono 8");
const QString kShortSummary = QStringLiteral("64x64");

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
}

class GraphicsEngineChromeStatusTests final : public QObject
{
    Q_OBJECT

private slots:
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

        for (const char* name : {"EngineStatusFps", "EngineStatusZoom", "EngineStatusPointer",
                                 "EngineStatusMode", "EngineStatusModeButton", "EngineStatusViewButton"})
        {
            QWidget* other = statusWidget(chrome, name);
            QVERIFY2(!coveredBy(label, other),
                     qPrintable(QStringLiteral("summary is covered by %1").arg(QString::fromLatin1(name))));
        }
    }

    void moderatelyNarrowBarDropsPointerBeforeControls()
    {
        QMainWindow window;
        GraphicsEngineChrome chrome(&window);
        window.setCentralWidget(new QWidget(&window));
        window.setStatusBar(chrome.statusBar());
        chrome.updateModeAvailability(true, true, false, false);

        chrome.setStatusTexts(QStringLiteral("Image"),
                              QStringLiteral("Mono 8"),
                              kSummary,
                              QStringLiteral("X: 12345  Y: 12345  Z: 12345"),
                              QStringLiteral("100%"),
                              QStringLiteral("30 fps"));
        window.show();
        chrome.statusBar()->setFixedWidth(360);
        QApplication::processEvents();

        QLabel* label = summaryLabel(chrome);
        QWidget* pointer = statusWidget(chrome, "EngineStatusPointer");
        QWidget* mode = statusWidget(chrome, "EngineStatusModeButton");
        QWidget* view = statusWidget(chrome, "EngineStatusViewButton");
        QVERIFY(label != nullptr && pointer != nullptr && mode != nullptr && view != nullptr);

        QVERIFY2(!pointer->isVisible(), "the coordinate readout is dropped before the live controls");
        QVERIFY2(mode->isVisible(), "the display-mode control stays visible");
        QVERIFY2(view->isVisible(), "the color-view control stays visible");
        QVERIFY2(label->width() >= label->fontMetrics().horizontalAdvance(kSummary),
                 "the summary keeps its full text");
        QVERIFY(!coveredBy(label, mode));
        QVERIFY(!coveredBy(label, view));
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
};

QTEST_MAIN(GraphicsEngineChromeStatusTests)

#include "GraphicsEngineChromeStatusTests.moc"
