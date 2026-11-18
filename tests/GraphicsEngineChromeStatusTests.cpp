#include "engine/chrome/GraphicsEngineChrome.h"

#include <QLabel>
#include <QMainWindow>
#include <QStatusBar>
#include <QWidget>
#include <QtTest/QtTest>

namespace
{
const QString kSummary = QStringLiteral("1280x1024 Mono 8");

[[nodiscard]] QLabel* summaryLabel(GraphicsEngineChrome& chrome)
{
    return chrome.statusBar()->findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
}
}

class GraphicsEngineChromeStatusTests final : public QObject
{
    Q_OBJECT

private slots:
    void narrowStatusBarKeepsFullSummaryVisible()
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
        QVERIFY2(label->isVisible(), "the image summary label must stay visible in a narrow status bar");

        const int needed = label->fontMetrics().horizontalAdvance(kSummary);
        QVERIFY2(label->width() >= needed,
                 qPrintable(QStringLiteral("summary width %1 is below text advance %2")
                                .arg(label->width())
                                .arg(needed)));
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
