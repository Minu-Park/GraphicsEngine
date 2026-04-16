#include "VtkViewBackend.h"

#include "graphics/GraphicsWidget.h"

#include <QAction>
#include <QIcon>
#include <QFileInfo>
#include <QVBoxLayout>

#include <vtkOBJReader.h>
#include <vtkPLYReader.h>
#include <vtkSTLReader.h>
#include <vtkXMLPolyDataReader.h>

VtkViewBackend::VtkViewBackend(QWidget* parent)
    : QWidget(parent)
    , m_widget(new GraphicsWidget(this))
    , m_actionInspectPoints(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-measure-48.png")),
                                        tr("Inspect Points"),
                                        this))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_widget);

    m_widget->setViewMode(GraphicsViewMode::ThreeD);
    m_actionInspectPoints->setCheckable(true);

    connect(m_actionInspectPoints, &QAction::toggled, this, [this](const bool enabled)
    {
        m_widget->setPointInspectionEnabled(enabled);
    });
    connect(m_widget, &GraphicsWidget::hoverInfoChanged, this, &VtkViewBackend::hoverInfoChanged);
}

void VtkViewBackend::setRangeFrame(const RangeFrame& frame)
{
    m_widget->setViewMode(GraphicsViewMode::ThreeD);
    m_widget->setFrame(frame);
    m_statusSummary = tr("Surface %1x%2")
        .arg(frame.width)
        .arg(frame.height);
}

void VtkViewBackend::setPointCloud(const PointCloudData& cloud)
{
    m_cloud = cloud;
    m_widget->setPointCloud(cloud);

    const std::size_t pointCount = cloud.xyz.size() / 3U;
    m_statusSummary = tr("Point cloud %1 pts")
        .arg(pointCount);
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
    m_statusSummary = tr("Geometry %1 pts / %2 cells")
        .arg(polyData->GetNumberOfPoints())
        .arg(polyData->GetNumberOfCells());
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
    m_statusSummary = tr("No 3D frame");
}

void VtkViewBackend::resetView()
{
    m_widget->resetCamera();
}

void VtkViewBackend::setPointInspectionEnabled(const bool enabled)
{
    m_actionInspectPoints->setChecked(enabled);
}

bool VtkViewBackend::isPointInspectionEnabled() const noexcept
{
    return m_actionInspectPoints->isChecked();
}

QString VtkViewBackend::statusSummary() const
{
    return m_statusSummary.isEmpty() ? tr("No 3D frame") : m_statusSummary;
}

QAction* VtkViewBackend::actionInspectPoints() const noexcept
{
    return m_actionInspectPoints;
}
