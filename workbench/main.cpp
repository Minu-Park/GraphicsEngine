#include "WorkbenchAdapter.h"
#include "WorkbenchFixtures.h"
#include "WorkbenchWindow.h"
#include "tests/WorkbenchExercise.h"
#include "tests/WorkbenchPixels.h"
#include "tests/WorkbenchRhiChecks.h"
#include "engine/GraphicsViewer.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDebug>
#include <QTimer>

#include <string_view>

using namespace ge::workbench;

int main(int argc, char* argv[])
{
    // In Cocoa, QWidget hiding alone does not suppress the application's
    // normal foreground transform. The probe must not steal focus.
    for (int i = 1; i < argc; ++i) {
        const auto arg = std::string_view(argv[i]);
        if (arg == "--smoke" || arg == "--exercise" || arg == "--verify-pixels"
            || arg.substr(0, sizeof("--verify-pixels=") - 1) == "--verify-pixels="
            || arg == "--verify-rhi-native" || arg == "--verify-point-pick"
            || arg == "--verify-point-size-uploads" || arg == "--verify-surface-pick"
            || arg == "--verify-pixelgrid-pick" || arg == "--verify-scalar-image-pick")
            qputenv("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM", "1");
    }
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("GeWorkbench"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Inspect synthetic Image and Range frames in the native GraphicsEngine viewer."));
    parser.addHelpOption();
    parser.addOption({QStringLiteral("range"), QStringLiteral("Start on the Range source in Surface 3D mode.")});
    parser.addOption({QStringLiteral("smoke"), QStringLiteral("Check both committed source snapshots and exit (default timeout: 15 s).")});
    parser.addOption({QStringLiteral("exercise"), QStringLiteral("Verify composition, replay, latest delivery and tab transfers using committed image data.")});
    parser.addOption({QStringLiteral("verify-pixels"), QStringLiteral("Verify viewport output for image or surface."), QStringLiteral("mode")});
    parser.addOption({QStringLiteral("verify-rhi-native"), QStringLiteral("Verify native RHI surface, point-cloud and depth framebuffers and camera-only redraw.")});
    parser.addOption({QStringLiteral("verify-point-pick"), QStringLiteral("Verify native point inspection reads the last submitted frame.")});
    parser.addOption({QStringLiteral("verify-point-size-uploads"), QStringLiteral("Verify submitted point sizes change pixels without re-uploading geometry.")});
    parser.addOption({QStringLiteral("verify-surface-pick"), QStringLiteral("Verify native surface inspection reads the last submitted frame.")});
    parser.addOption({QStringLiteral("verify-pixelgrid-pick"), QStringLiteral("Verify PixelGrid keeps pixel X/Y and original depth at the submitted surface.")});
    parser.addOption({QStringLiteral("verify-scalar-image-pick"), QStringLiteral("Verify exact raw signed or unsigned Mono32 in the submitted native surface."), QStringLiteral("domain")});
    parser.addOption({QStringLiteral("quit-after-ms"), QStringLiteral("Close after a positive number of milliseconds, or set the probe timeout."), QStringLiteral("ms")});
    parser.process(app);

    const bool smoke = parser.isSet(QStringLiteral("smoke"));
    const bool range = parser.isSet(QStringLiteral("range"));
    const bool exercise = parser.isSet(QStringLiteral("exercise"));
    const bool pixels = parser.isSet(QStringLiteral("verify-pixels"));
    const QString pixelMode = parser.value(QStringLiteral("verify-pixels"));
    const bool rhiNative = parser.isSet(QStringLiteral("verify-rhi-native"));
    const bool pointPick = parser.isSet(QStringLiteral("verify-point-pick"));
    const bool pointSize = parser.isSet(QStringLiteral("verify-point-size-uploads"));
    const bool surfacePick = parser.isSet(QStringLiteral("verify-surface-pick"));
    const bool pixelGridPick = parser.isSet(QStringLiteral("verify-pixelgrid-pick"));
    const bool scalarPick = parser.isSet(QStringLiteral("verify-scalar-image-pick"));
    const int rhiModes = int(rhiNative) + int(pointPick) + int(pointSize)
        + int(surfacePick) + int(pixelGridPick) + int(scalarPick);
    if (rhiModes > 1 || (rhiModes && (smoke || range || exercise || pixels))) {
        qCritical("RHI verification modes run separately from each other and other probe modes");
        return 2;
    }
    if (rhiModes) {
        if (scalarPick) {
            const auto domain = parser.value(QStringLiteral("verify-scalar-image-pick"));
            if (domain == QStringLiteral("signed"))
                return tests::verifyScalarImagePick(app, true);
            if (domain == QStringLiteral("unsigned"))
                return tests::verifyScalarImagePick(app, false);
            qCritical("--verify-scalar-image-pick requires signed or unsigned");
            return 2;
        }
        if (pointSize) return tests::verifyPointSizeUploadReuse(app);
        if (pointPick) return tests::verifyRangePick(app, false);
        if (surfacePick) return tests::verifyRangePick(app, true);
        if (pixelGridPick) return tests::verifyRangePick(app, true, true);
        return tests::verifyRhiNative(app);
    }
    if (pixels && (smoke || range || exercise
                   || (pixelMode != QStringLiteral("image") && pixelMode != QStringLiteral("surface")))) {
        qCritical("--verify-pixels requires image or surface, without other probe modes");
        return 2;
    }
    if (exercise && (smoke || range)) {
        qCritical("--exercise must run separately from --smoke and --range");
        return 2;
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

    WorkbenchWindow window;
    if (probe) {
        window.setAttribute(Qt::WA_ShowWithoutActivating);
        // The RHI surface probe submits only to a real exposed window; the 2D
        // raster and smoke/exercise checks stay display-free.
        if (!(pixels && pixelMode == QStringLiteral("surface")))
            window.setAttribute(Qt::WA_DontShowOnScreen);
    }
    window.show();
    QTimer startup;
    bool confirmed = false;
    tests::Exercise check;
    tests::PixelProbe pixelCheck{pixelMode == QStringLiteral("surface")};
    if (probe || range) {
        QObject::connect(&startup, &QTimer::timeout, &window, [&] {
            auto& adapter = window.adapter();
            if (pixels) {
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
        QTimer::singleShot(timeout, &window, [probe, pixels, &app] {
            if (probe)
                qCritical("%s", pixels ? "Timed out waiting for matching viewport output"
                                        : "Timed out waiting for the requested source commits");
            app.exit(probe ? 1 : 0);
        });
    }
    const int result = app.exec();
    return probe && !confirmed && result == 0 ? 1 : result;
}
