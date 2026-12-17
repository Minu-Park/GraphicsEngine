#include "WorkbenchAdapter.h"
#include "WorkbenchFixtures.h"
#include "WorkbenchWindow.h"
#include "tests/WorkbenchExercise.h"
#include "tests/WorkbenchPixels.h"
#include "engine/GraphicsViewer.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDebug>
#include <QTimer>
#include <QWindow>

#include <string_view>

using namespace ge::workbench;

int main(int argc, char* argv[])
{
    // In Cocoa, QWidget hiding alone does not suppress the application's
    // normal foreground transform. The probe must not steal focus.
    for (int i = 1; i < argc; ++i) {
        const auto arg = std::string_view(argv[i]);
        if (arg == "--smoke" || arg == "--exercise" || arg == "--verify-pixels"
            || arg.substr(0, sizeof("--verify-pixels=") - 1) == "--verify-pixels=")
            qputenv("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM", "1");
    }
    GraphicsViewer::installDefaultSurfaceFormat();
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("GeWorkbench"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Inspect synthetic Image and Range frames in the native GraphicsEngine viewer."));
    parser.addHelpOption();
    parser.addOption({QStringLiteral("range"), QStringLiteral("Start on the Range source in Surface 3D mode.")});
    parser.addOption({QStringLiteral("smoke"), QStringLiteral("Check both committed source snapshots and exit (default timeout: 15 s).")});
    parser.addOption({QStringLiteral("exercise"), QStringLiteral("Verify composition, replay, latest delivery and tab transfers using committed image data.")});
    parser.addOption({QStringLiteral("verify-pixels"), QStringLiteral("Verify hidden viewport output for image or surface."), QStringLiteral("mode")});
    parser.addOption({QStringLiteral("map-probe-window"), QStringLiteral("Map the explicitly selected software surface probe without activating it.")});
    parser.addOption({QStringLiteral("quit-after-ms"), QStringLiteral("Close after a positive number of milliseconds, or set the probe timeout."), QStringLiteral("ms")});
    parser.process(app);

    const bool smoke = parser.isSet(QStringLiteral("smoke"));
    const bool range = parser.isSet(QStringLiteral("range"));
    const bool exercise = parser.isSet(QStringLiteral("exercise"));
    const bool pixels = parser.isSet(QStringLiteral("verify-pixels"));
    const QString pixelMode = parser.value(QStringLiteral("verify-pixels"));
    const bool mapProbeWindow = parser.isSet(QStringLiteral("map-probe-window"));
    if (pixels && (smoke || range || exercise
                   || (pixelMode != QStringLiteral("image") && pixelMode != QStringLiteral("surface")))) {
        qCritical("--verify-pixels requires image or surface, without other probe modes");
        return 2;
    }
    if (exercise && (smoke || range)) {
        qCritical("--exercise must run separately from --smoke and --range");
        return 2;
    }
    if (mapProbeWindow) {
        bool softwareProbe = false;
#if defined(Q_OS_LINUX)
        softwareProbe = QApplication::platformName() == QStringLiteral("xcb")
            && qgetenv("QT_XCB_GL_INTEGRATION") == "xcb_glx"
            && qgetenv("LIBGL_ALWAYS_SOFTWARE") == "1";
#elif defined(Q_OS_WIN)
        softwareProbe = QApplication::platformName() == QStringLiteral("windows")
            && qgetenv("QT_OPENGL") == "software"
            && tests::appLocalSoftwareWgl();
#endif
        const bool canMap = softwareProbe && pixels && pixelMode == QStringLiteral("surface");
        if (!canMap) {
            qCritical("--map-probe-window requires an explicitly configured software --verify-pixels surface probe");
            return 2;
        }
    }
    const bool probe = smoke || exercise || pixels;
    int timeout = probe ? 15000 : 0;
    if (parser.isSet(QStringLiteral("quit-after-ms"))) {
        bool ok = false;
        timeout = parser.value(QStringLiteral("quit-after-ms")).toInt(&ok);
        if (!ok || timeout <= 0) {
            qCritical("--quit-after-ms requires a positive integer");
            return 2;
        }
    }

    bool windowExposed = false;
    WorkbenchWindow window;
    if (probe) {
        window.setAttribute(Qt::WA_ShowWithoutActivating);
        if (!mapProbeWindow) window.setAttribute(Qt::WA_DontShowOnScreen);
    }
    window.show();
    QTimer startup;
    bool confirmed = false;
    tests::Exercise check;
    tests::PixelProbe pixelCheck{pixelMode == QStringLiteral("surface"), mapProbeWindow};
    if (probe || range) {
        QObject::connect(&startup, &QTimer::timeout, &window, [&] {
            auto& adapter = window.adapter();
            if (pixels) {
                if (mapProbeWindow) {
                    const auto* nativeWindow = window.windowHandle();
                    if (!nativeWindow || !nativeWindow->isExposed()) return;
                    if (!windowExposed) {
#ifdef Q_OS_WIN
                        qInfo("Windows software surface probe window exposed");
#else
                        qInfo("Xcb software surface probe window exposed");
#endif
                    }
                    windowExposed = true;
                }
                const auto result = pixelCheck.advance(adapter, window);
                if (!result) return;
                startup.stop();
                confirmed = *result == 0;
                app.exit(*result);
                return;
            }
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
        QTimer::singleShot(timeout, &window, [probe, pixels, mapProbeWindow, &windowExposed, &app] {
            if (mapProbeWindow && !windowExposed)
                qCritical("Timed out waiting for software surface probe window exposure");
            else if (probe)
                qCritical("%s", pixels ? "Timed out waiting for matching viewport output"
                                        : "Timed out waiting for the requested source commits");
            app.exit(probe ? 1 : 0);
        });
    }
    const int result = app.exec();
    return probe && !confirmed && result == 0 ? 1 : result;
}
