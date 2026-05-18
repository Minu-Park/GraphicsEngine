#include "engine/GraphicsEngine.h"
#include "engine/adapters/Basler/Blaze/BlazeScene3DAdapter.h"
#if defined(GRAPHICSENGINE_HAS_GOPXL)
#include "engine/adapters/LMI/Gocator/GocatorLiveSource.h"
#endif

#include <QApplication>
#include <QCheckBox>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDebug>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QSurfaceFormat>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>
#include <QVTKOpenGLNativeWidget.h>

#include <memory>
#include <utility>

#include "CameraSystem.h"
#include "Utility/Qt/QCameraWidget.h"
#include "Utility/Qt/QtConverter.h"

static void applyApplicationStyleSheet(QApplication& app)
{
    QFile file(QStringLiteral(":/Resources/Style.qss"));
    if (!file.open(QFile::ReadOnly | QFile::Text))
    {
        return;
    }

    QTextStream stream(&file);
    app.setStyleSheet(stream.readAll());
}

int main(int argc, char* argv[])
{
    QSurfaceFormat surfaceFormat = QVTKOpenGLNativeWidget::defaultFormat();
    surfaceFormat.setSamples(0);
    surfaceFormat.setSwapInterval(0);
    QSurfaceFormat::setDefaultFormat(surfaceFormat);

    QApplication app(argc, argv);
    app.setWindowIcon(QIcon(QStringLiteral(":/Resources/Icon.png")));
    applyApplicationStyleSheet(app);

    QCommandLineParser parser;
    parser.addHelpOption();
    const QCommandLineOption gocatorOption(QStringList{QStringLiteral("gocator")},
                                           QStringLiteral("Use LMI Gocator/GoPxL live source."));
    const QCommandLineOption gocatorIpOption(QStringList{QStringLiteral("gocator-ip")},
                                             QStringLiteral("Gocator IPv4 address. Empty value uses discovery."),
                                             QStringLiteral("ip"));
    const QCommandLineOption gocatorProfileOutputOption(
        QStringList{QStringLiteral("gocator-profile-output")},
        QStringLiteral("Configure GDP profile output before streaming."));
    const QCommandLineOption gocatorScanLengthOption(QStringList{QStringLiteral("gocator-scan-mm")},
                                                     QStringLiteral("Gocator scan length in millimeters."),
                                                     QStringLiteral("mm"),
                                                     QStringLiteral("20"));
    parser.addOption(gocatorOption);
    parser.addOption(gocatorIpOption);
    parser.addOption(gocatorProfileOutputOption);
    parser.addOption(gocatorScanLengthOption);
    parser.process(app);

    QMainWindow main;
    auto* widget = new GraphicsEngine(&main);
    widget->resize(1600, 900);
    main.setCentralWidget(widget);
    main.setWindowTitle(" ");

    std::unique_ptr<CameraSystem> cameraSystem;
#if defined(GRAPHICSENGINE_HAS_GOPXL)
    std::unique_ptr<GocatorLiveSource> gocatorSource;
#endif

#if defined(GRAPHICSENGINE_HAS_GOPXL)
    gocatorSource = std::make_unique<GocatorLiveSource>();
    auto* dock = new QDockWidget(QStringLiteral("Gocator"), &main);
    auto* panel = new QWidget(dock);
    auto* layout = new QVBoxLayout(panel);
    auto* form = new QFormLayout();
    auto* ipEdit = new QLineEdit(panel);
    auto* scanLengthSpin = new QDoubleSpinBox(panel);
    auto* profileOutputCheck = new QCheckBox(panel);
    auto* statusLabel = new QLabel(QStringLiteral("Idle"), panel);
    auto* buttonRow = new QHBoxLayout();
    auto* startButton = new QPushButton(QStringLiteral("Start"), panel);
    auto* stopButton = new QPushButton(QStringLiteral("Stop"), panel);

    ipEdit->setText(parser.value(gocatorIpOption));
    scanLengthSpin->setRange(0.1, 100000.0);
    scanLengthSpin->setDecimals(3);
    scanLengthSpin->setSuffix(QStringLiteral(" mm"));
    scanLengthSpin->setValue(parser.value(gocatorScanLengthOption).toDouble());
    profileOutputCheck->setChecked(parser.isSet(gocatorProfileOutputOption));
    stopButton->setEnabled(false);

    form->addRow(QStringLiteral("IP"), ipEdit);
    form->addRow(QStringLiteral("Length"), scanLengthSpin);
    form->addRow(QStringLiteral("Profile output"), profileOutputCheck);
    buttonRow->addWidget(startButton);
    buttonRow->addWidget(stopButton);
    layout->addLayout(form);
    layout->addLayout(buttonRow);
    layout->addWidget(statusLabel);
    dock->setWidget(panel);
    main.addDockWidget(Qt::RightDockWidgetArea, dock);

    const auto startGocator = [source = gocatorSource.get(),
                               target = QPointer<GraphicsEngine>(widget),
                               ipEdit,
                               scanLengthSpin,
                               profileOutputCheck,
                               statusLabel,
                               startButton,
                               stopButton]() {
        try
        {
            GocatorLiveSource::Options options;
            options.ipAddress = ipEdit->text().trimmed().toStdString();
            options.scanLengthMm = scanLengthSpin->value();
            options.configureProfileOutput = profileOutputCheck->isChecked();

            statusLabel->setText(QStringLiteral("Starting"));
            startButton->setEnabled(false);
            source->start(options, [target](GraphicsScene3D&& scene) mutable {
                if (target.isNull())
                {
                    return;
                }

                QMetaObject::invokeMethod(target.data(),
                                          [target, scene = std::move(scene)]() mutable {
                                              if (!target.isNull())
                                              {
                                                  target->setScene3D(std::move(scene));
                                              }
                                          },
                                          Qt::QueuedConnection);
            });
            statusLabel->setText(QStringLiteral("Running"));
            stopButton->setEnabled(true);
        }
        catch (const std::exception& error)
        {
            statusLabel->setText(QStringLiteral("Error"));
            startButton->setEnabled(true);
            stopButton->setEnabled(false);
            qWarning() << "Gocator start failed:" << error.what();
        }
    };

    QObject::connect(startButton, &QPushButton::clicked, &main, startGocator);
    QObject::connect(stopButton, &QPushButton::clicked, &main, [source = gocatorSource.get(),
                                                               statusLabel,
                                                               startButton,
                                                               stopButton]() {
        source->stop();
        statusLabel->setText(QStringLiteral("Stopped"));
        startButton->setEnabled(true);
        stopButton->setEnabled(false);
    });

    if (parser.isSet(gocatorOption))
    {
        QTimer::singleShot(0, &main, startGocator);
    }

    QObject::connect(&app, &QCoreApplication::aboutToQuit, [source = gocatorSource.get()]() {
        source->stop();
    });
#else
    if (parser.isSet(gocatorOption))
    {
        parser.showHelp(1);
    }
#endif

    if (!parser.isSet(gocatorOption))
    {
        cameraSystem = std::make_unique<CameraSystem>();
        auto* cam = cameraSystem->addCamera();

        auto* dock = new QDockWidget(QStringLiteral("Camera"), &main);
        auto* cameraWidget = new QCameraWidget(dock, cam);
        dock->setWidget(cameraWidget);
        main.addDockWidget(Qt::RightDockWidgetArea, dock);

        const auto grabCallbackId = cam->registerGrabCallback([widget, cam](const CPylonImage& pylonImage, size_t) {
            const QImage image = convertPylonImageToQImage(pylonImage);
            if (!image.isNull())
            {
                widget->setImage(image);
            }

            cam->ready();
        });

        const BlazeScene3DAdapter scene3DAdapter;
        const auto grab3DCallbackId = cam->registerGrab3DCallback(
            [widget, cam, scene3DAdapter](const Pylon::CPylonDataContainer& container, size_t) {
                const GraphicsScene3DRequest request = widget->scene3DRequest();
                auto scene = scene3DAdapter.convert(container, request);
                if (scene.has_value())
                {
                    widget->setScene3D(std::move(*scene));
                }
                cam->ready();
            });

        QObject::connect(&app, &QCoreApplication::aboutToQuit, [cam, grabCallbackId, grab3DCallbackId]() {
            cam->deregisterGrabCallback(grabCallbackId);
            cam->deregisterGrab3DCallback(grab3DCallbackId);
            cam->stop();
        });
    }

    main.show();

    return app.exec();
}
