#include "VtkViewBackend.h"

#include "graphics/GraphicsWidget.h"

#include <QFileInfo>
#include <QVBoxLayout>

#include <vtkOBJReader.h>
#include <vtkPLYReader.h>
#include <vtkSTLReader.h>
#include <vtkXMLPolyDataReader.h>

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

bool VtkViewBackend::loadGeometryFile(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();

    vtkSmartPointer<vtkPolyData> polyData;
    if (suffix == "ply")
    {
        auto plyReader = vtkSmartPointer<vtkPLYReader>::New();
        plyReader->SetFileName(filePath.toUtf8().constData());
        plyReader->Update();
        polyData = plyReader->GetOutput();
    }
    else if (suffix == "stl")
    {
        auto stlReader = vtkSmartPointer<vtkSTLReader>::New();
        stlReader->SetFileName(filePath.toUtf8().constData());
        stlReader->Update();
        polyData = stlReader->GetOutput();
    }
    else if (suffix == "obj")
    {
        auto objReader = vtkSmartPointer<vtkOBJReader>::New();
        objReader->SetFileName(filePath.toUtf8().constData());
        objReader->Update();
        polyData = objReader->GetOutput();
    }
    else if (suffix == "vtp")
    {
        auto xmlReader = vtkSmartPointer<vtkXMLPolyDataReader>::New();
        xmlReader->SetFileName(filePath.toUtf8().constData());
        xmlReader->Update();
        polyData = xmlReader->GetOutput();
    }
    else
    {
        return false;
    }

    if (polyData == nullptr || polyData->GetNumberOfPoints() == 0)
    {
        return false;
    }

    m_widget->setViewMode(GraphicsViewMode::ThreeD);
    m_widget->setPolyData(polyData);
    return true;
}

bool VtkViewBackend::canLoadGeometryFile(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    return suffix == "ply" || suffix == "stl" || suffix == "obj" || suffix == "vtp";
}

void VtkViewBackend::clearData()
{
    m_widget->clearFrame();
}

void VtkViewBackend::resetView()
{
    m_widget->resetCamera();
}
