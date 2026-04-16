#include "MainWindow.h"

#include "mqit/Modules/GraphicsWidget.h"

#include <QImage>
#include <QImageReader>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>

#include <cmath>

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
{
    buildUi();
    m_graphicsWidget->setImage(createSyntheticImage());
    m_graphicsWidget->setFPSEnable(true);
}

void MainWindow::buildUi()
{
    auto* centralWidget = new QWidget(this);
    auto* rootLayout = new QVBoxLayout(centralWidget);

    m_graphicsWidget = new MQIT::GraphicsWidget(centralWidget);
    m_reloadButton = new QPushButton(tr("Reload Synthetic Image"), centralWidget);

    rootLayout->addWidget(m_reloadButton);
    rootLayout->addWidget(m_graphicsWidget, 1);

    setCentralWidget(centralWidget);
    resize(1280, 800);
    setWindowTitle(tr("GraphicsEngine"));

    connect(m_reloadButton, &QPushButton::clicked, this, [this]()
    {
        m_graphicsWidget->setImage(createSyntheticImage());
    });
}

QImage MainWindow::createSyntheticImage() const
{
    constexpr int width = 1152;
    constexpr int height = 640;
    QImage image(width, height, QImage::Format_Grayscale16);

    for (int y = 0; y < height; ++y)
    {
        auto* line = reinterpret_cast<quint16*>(image.scanLine(y));
        for (int x = 0; x < width; ++x)
        {
            const double nx = static_cast<double>(x) / static_cast<double>(width);
            const double ny = static_cast<double>(y) / static_cast<double>(height);
            const double peakA = 12000.0 * std::exp(-((nx - 0.32) * (nx - 0.32) + (ny - 0.42) * (ny - 0.42)) / 0.0035);
            const double peakB = 8000.0 * std::exp(-((nx - 0.71) * (nx - 0.71) + (ny - 0.58) * (ny - 0.58)) / 0.0070);
            const double ripple = 1800.0 * std::sin(nx * 24.0) + 1200.0 * std::cos(ny * 14.0);
            const double tilt = 32000.0 * nx + 9000.0 * ny;
            double value = 8000.0 + tilt + ripple + peakA + peakB;

            if ((x > 180 && x < 230 && y > 120 && y < 360)
                || (x > 830 && x < 860 && y > 80 && y < 510)
                || (x < 32)
                || (y < 16))
            {
                value = 0.0;
            }

            value = std::clamp(value, 0.0, 65535.0);
            line[x] = static_cast<quint16>(value);
        }
    }

    return image;
}
