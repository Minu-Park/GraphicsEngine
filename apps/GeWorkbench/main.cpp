#include "WorkbenchAdapter.h"
#include "WorkbenchFixtures.h"
#include "WorkbenchWindow.h"
#include "engine/GraphicsViewer.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDebug>
#include <QTimer>

using namespace ge::workbench;

int main(int argc, char* argv[])
{
    GraphicsViewer::installDefaultSurfaceFormat();
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("GeWorkbench"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Inspect synthetic Image and Range frames in the native GraphicsEngine viewer."));
    parser.addHelpOption();
    parser.addOption({QStringLiteral("range"), QStringLiteral("Start on the Range source.")});
    parser.addOption({QStringLiteral("smoke"), QStringLiteral("Check both committed source snapshots and exit (default timeout: 15 s).")});
    parser.addOption({QStringLiteral("quit-after-ms"), QStringLiteral("Close after a positive number of milliseconds, or set the smoke timeout."), QStringLiteral("ms")});
    parser.process(app);

    const bool smoke = parser.isSet(QStringLiteral("smoke"));
    const bool range = parser.isSet(QStringLiteral("range"));
    int timeout = smoke ? 15000 : 0;
    if (parser.isSet(QStringLiteral("quit-after-ms"))) {
        bool ok = false;
        timeout = parser.value(QStringLiteral("quit-after-ms")).toInt(&ok);
        if (!ok || timeout <= 0) {
            qCritical("--quit-after-ms requires a positive integer");
            return 2;
        }
    }

    WorkbenchWindow window;
    window.show();
    QTimer startup;
    bool confirmed = false;
    if (smoke || range) {
        QObject::connect(&startup, &QTimer::timeout, &window, [&] {
            auto& adapter = window.adapter();
            if (!adapter.ready())
                return;
            startup.stop();
            if (range && !adapter.selectSource(FixtureKind::Range)) {
                qWarning("Unable to select the Range source");
                if (smoke)
                    app.exit(1);
                return;
            }
            if (smoke) {
                confirmed = true;
                qInfo("Both synthetic source snapshots committed");
                app.exit(0);
            }
        });
        startup.start(50);
        if (!smoke) {
            QTimer::singleShot(15000, &startup, [&startup] {
                if (startup.isActive()) {
                    startup.stop();
                    qWarning("Range startup selection timed out");
                }
            });
        }
    }
    if (timeout > 0) {
        QTimer::singleShot(timeout, &window, [smoke, &app] {
            if (smoke)
                qCritical("Timed out waiting for both synthetic source snapshots");
            app.exit(smoke ? 1 : 0);
        });
    }
    const int result = app.exec();
    return smoke && !confirmed && result == 0 ? 1 : result;
}
