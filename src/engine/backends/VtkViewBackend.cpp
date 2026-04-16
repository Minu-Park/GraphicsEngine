#include "VtkViewBackend.h"

#include "graphics/GraphicsWidget.h"

#include <QVBoxLayout>

VtkViewBackend::VtkViewBackend(QWidget* parent)
    : QWidget(parent)
    , m_widget(new GraphicsWidget(this))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_widget);

    m_widget->setViewMode(GraphicsViewMode::ThreeD);
}

void VtkViewBackend::setRangeFrame(const RangeFrame& frame)
{
    m_widget->setViewMode(GraphicsViewMode::ThreeD);
    m_widget->setFrame(frame);
}

void VtkViewBackend::setPointCloud(const PointCloudData& cloud)
{
    m_cloud = cloud;
    m_widget->clearFrame();
}

void VtkViewBackend::clearData()
{
    m_widget->clearFrame();
}

void VtkViewBackend::resetView()
{
    m_widget->resetCamera();
}
