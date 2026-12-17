#include "WorkbenchAdapter.h"
#include "WorkbenchFixtures.h"
#include "WorkbenchWindow.h"
#include "tests/WorkbenchExercise.h"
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
    parser.addOption({QStringLiteral("range"), QStringLiteral("Start on the Range source in Surface 3D mode.")});
    parser.addOption({QStringLiteral("smoke"), QStringLiteral("Check both committed source snapshots and exit (default timeout: 15 s).")});
    parser.addOption({QStringLiteral("exercise"), QStringLiteral("Verify composition, replay, latest delivery and tab transfers using committed image data.")});
    parser.addOption({QStringLiteral("quit-after-ms"), QStringLiteral("Close after a positive number of milliseconds, or set the probe timeout."), QStringLiteral("ms")});
    parser.process(app);

    const bool smoke = parser.isSet(QStringLiteral("smoke"));
    const bool range = parser.isSet(QStringLiteral("range"));
    const bool exercise = parser.isSet(QStringLiteral("exercise"));
    if (exercise && (smoke || range)) {
        qCritical("--exercise must run separately from --smoke and --range");
        return 2;
    }
    const bool probe = smoke || exercise;
    int timeout = probe ? 15000 : 0;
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
    tests::Exercise check;
    if (probe || range) {
        QObject::connect(&startup, &QTimer::timeout, &window, [&] {
            auto& adapter = window.adapter();
            if (check.step == tests::Exercise::Initial && !adapter.ready())
                return;
            if (exercise) {
                const auto result = check.advance(adapter);
                if (!result) return;
                startup.stop();
                confirmed = *result == 0;
                if (!confirmed)
                    qCritical() << "Image exercise failed at step" << static_cast<int>(check.step);
                app.exit(*result);
                return;
            }
            startup.stop();
            if (range && (!adapter.setRangeSurface(true)
                          || adapter.status().mode != GraphicsDisplayMode::Surface3D)) {
                qWarning("Unable to select the Range source in Surface 3D mode");
                if (smoke)
                    app.exit(1);
                return;
            }
            if (smoke) {
                confirmed = true;
                qInfo("%s", range ? "Both source snapshots committed; Range Surface 3D selected"
                                  : "Both synthetic source snapshots committed");
                app.exit(0);
            }
        });
        startup.start(50);
        if (!probe) {
            QTimer::singleShot(15000, &startup, [&startup] {
                if (startup.isActive()) {
                    startup.stop();
                    qWarning("Range startup selection timed out");
                }
            });
        }
    }
    if (timeout > 0) {
        QTimer::singleShot(timeout, &window, [probe, &app] {
            if (probe)
                qCritical("Timed out waiting for the requested source commits");
            app.exit(probe ? 1 : 0);
        });
    }
    const int result = app.exec();
    return probe && !confirmed && result == 0 ? 1 : result;
}
