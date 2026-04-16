#include "GraphicsEngine.h"

#include "engine/backends/ImageViewBackend.h"
#include "engine/backends/VtkViewBackend.h"
#include "engine/io/SceneFileLoader.h"
#include "mqit/Modules/GraphicsWidget.h"

#include <QPalette>
#include <QStackedLayout>

GraphicsEngine::GraphicsEngine(QWidget* parent)
    : QWidget(parent)
    , m_stackedLayout(new QStackedLayout(this))
    , m_imageBackend(new ImageViewBackend(this))
    , m_vtkBackend(new VtkViewBackend(this))
{
    m_stackedLayout->setContentsMargins(0, 0, 0, 0);
    m_stackedLayout->addWidget(m_imageBackend);
    m_stackedLayout->addWidget(m_vtkBackend);

    connect(m_imageBackend->widget(), &MQIT::GraphicsWidget::fileSelected, this, &GraphicsEngine::loadFile);

    applyLightSurfacePolicy();
    setDisplayOptions(m_displayOptions);
    refreshVisibleBackend();
}

void GraphicsEngine::loadFile(const QString& filePath)
{
    clearData();

    if (SceneFileLoader::isImageFile(filePath))
    {
        setImage(QImage(filePath));
        return;
    }

    if (SceneFileLoader::isGocatorCsvFile(filePath))
    {
        const auto frame = SceneFileLoader::loadGocatorCsv(filePath);
        if (frame.has_value())
        {
            setRangeFrame(*frame);
            setDisplayMode(GraphicsDisplayMode::Surface3D);
        }
        return;
    }

    if (VtkViewBackend::canLoadGeometryFile(filePath))
    {
        m_displayMode = GraphicsDisplayMode::Surface3D;
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        m_vtkBackend->loadGeometryFile(filePath);
    }
}

void GraphicsEngine::setImage(const QImage& image)
{
    m_sceneData.image = image;
    if (image.isNull())
    {
        m_sceneData.image.reset();
    }

    m_displayMode = GraphicsDisplayMode::Image2D;
    refreshVisibleBackend();
}

void GraphicsEngine::setRangeFrame(const RangeFrame& frame)
{
    m_sceneData.rangeFrame = frame;
    m_displayMode = GraphicsDisplayMode::Range2D;
    refreshVisibleBackend();
}

void GraphicsEngine::setPointCloud(const PointCloudData& cloud)
{
    m_sceneData.pointCloud = cloud;
    m_displayMode = GraphicsDisplayMode::PointCloud3D;
    refreshVisibleBackend();
}

void GraphicsEngine::setSceneData(const GraphicsSceneData& sceneData)
{
    m_sceneData = sceneData;

    if (m_sceneData.image.has_value())
    {
        m_displayMode = GraphicsDisplayMode::Image2D;
    }
    else if (m_sceneData.rangeFrame.has_value())
    {
        m_displayMode = GraphicsDisplayMode::Range2D;
    }
    else if (m_sceneData.pointCloud.has_value())
    {
        m_displayMode = GraphicsDisplayMode::PointCloud3D;
    }

    refreshVisibleBackend();
}

void GraphicsEngine::setDisplayMode(const GraphicsDisplayMode mode)
{
    m_displayMode = mode;
    refreshVisibleBackend();
}

void GraphicsEngine::setActiveChannel(const GraphicsChannel channel)
{
    if (m_activeChannel == channel)
    {
        return;
    }

    m_activeChannel = channel;
    if (m_displayMode == GraphicsDisplayMode::Range2D)
    {
        refreshVisibleBackend();
    }
}

void GraphicsEngine::setDisplayOptions(const GraphicsDisplayOptions& options)
{
    m_displayOptions = options;

    m_imageBackend->setDisplayOptions(options);
}

void GraphicsEngine::clearData()
{
    m_sceneData = {};
    m_imageBackend->clearData();
    m_vtkBackend->clearData();
}

void GraphicsEngine::resetView()
{
    if (m_displayMode == GraphicsDisplayMode::Surface3D
        || m_displayMode == GraphicsDisplayMode::PointCloud3D)
    {
        m_vtkBackend->resetView();
    }
    else
    {
        m_imageBackend->resetView(m_displayOptions);
    }
}

GraphicsDisplayMode GraphicsEngine::displayMode() const noexcept
{
    return m_displayMode;
}

GraphicsChannel GraphicsEngine::activeChannel() const noexcept
{
    return m_activeChannel;
}

void GraphicsEngine::applyLightSurfacePolicy()
{
    QPalette windowPalette = this->palette();
    windowPalette.setColor(QPalette::Window, Qt::white);
    windowPalette.setColor(QPalette::Base, Qt::white);
    windowPalette.setColor(QPalette::AlternateBase, QColor(248, 248, 248));
    windowPalette.setColor(QPalette::Text, Qt::black);
    windowPalette.setColor(QPalette::WindowText, Qt::black);

    setPalette(windowPalette);
    setAutoFillBackground(true);

    m_imageBackend->setPalette(windowPalette);
    m_imageBackend->setAutoFillBackground(true);
}

void GraphicsEngine::refreshVisibleBackend()
{
    switch (m_displayMode)
    {
    case GraphicsDisplayMode::Image2D:
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (m_sceneData.image.has_value())
        {
            m_imageBackend->setImage(*m_sceneData.image);
        }
        else
        {
            m_imageBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::Range2D:
        m_stackedLayout->setCurrentWidget(m_imageBackend);
        if (m_sceneData.rangeFrame.has_value() && m_sceneData.rangeFrame->isValid())
        {
            m_imageBackend->setRangeFrame(*m_sceneData.rangeFrame, m_activeChannel);
        }
        else
        {
            m_imageBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::Surface3D:
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        if (m_sceneData.rangeFrame.has_value() && m_sceneData.rangeFrame->isValid())
        {
            m_vtkBackend->setRangeFrame(*m_sceneData.rangeFrame);
        }
        else
        {
            m_vtkBackend->clearData();
        }
        break;

    case GraphicsDisplayMode::PointCloud3D:
        m_stackedLayout->setCurrentWidget(m_vtkBackend);
        if (m_sceneData.pointCloud.has_value())
        {
            m_vtkBackend->setPointCloud(*m_sceneData.pointCloud);
        }
        else if (m_sceneData.rangeFrame.has_value() && m_sceneData.rangeFrame->isValid())
        {
            m_vtkBackend->setRangeFrame(*m_sceneData.rangeFrame);
        }
        else
        {
            m_vtkBackend->clearData();
        }
        break;
    }

    if (m_displayMode == GraphicsDisplayMode::Image2D
        || m_displayMode == GraphicsDisplayMode::Range2D)
    {
        if (m_displayOptions.fitOnUpdate)
        {
            m_imageBackend->resetView(m_displayOptions);
        }
    }
}
