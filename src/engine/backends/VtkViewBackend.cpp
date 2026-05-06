#include "VtkViewBackend.h"

#include "graphics/vtk/VtkViewWidget.h"

#include <QAction>
#include <QFileInfo>
#include <QIcon>
#include <QVBoxLayout>

#include <vtkCellArray.h>
#include <vtkFloatArray.h>
#include <vtkOBJReader.h>
#include <vtkPLYReader.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSTLReader.h>
#include <vtkUnsignedCharArray.h>

#include <array>
#include <utility>
#include <vtkXMLPolyDataReader.h>
#include <QtConcurrent/QtConcurrentRun>
#include <QFutureWatcher>

namespace
{
[[nodiscard]] vtkSmartPointer<vtkPolyData> toPolyData(const SurfaceMeshData& mesh)
{
    if (!mesh.isValid())
    {
        return {};
    }

    const std::size_t pointCount = mesh.xyz.size() / 3U;
    const std::size_t triangleCount = mesh.triangles.size() / 3U;

    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetDataTypeToFloat();
    points->SetNumberOfPoints(static_cast<vtkIdType>(pointCount));
    for (std::size_t pointIndex = 0; pointIndex < pointCount; ++pointIndex)
    {
        const std::size_t offset = pointIndex * 3U;
        points->SetPoint(static_cast<vtkIdType>(pointIndex),
                         mesh.xyz[offset],
                         mesh.xyz[offset + 1U],
                         mesh.xyz[offset + 2U]);
    }

    auto cells = vtkSmartPointer<vtkCellArray>::New();
    cells->AllocateEstimate(static_cast<vtkIdType>(triangleCount), 3);
    for (std::size_t triangleIndex = 0; triangleIndex < triangleCount; ++triangleIndex)
    {
        const std::size_t offset = triangleIndex * 3U;
        const std::array<vtkIdType, 3> triangle{
            static_cast<vtkIdType>(mesh.triangles[offset]),
            static_cast<vtkIdType>(mesh.triangles[offset + 1U]),
            static_cast<vtkIdType>(mesh.triangles[offset + 2U])
        };
        cells->InsertNextCell(3, triangle.data());
    }

    auto polyData = vtkSmartPointer<vtkPolyData>::New();
    polyData->SetPoints(points);
    polyData->SetPolys(cells);

    if (!mesh.rgb.empty())
    {
        auto colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
        colors->SetName("RGB");
        colors->SetNumberOfComponents(3);
        colors->SetNumberOfTuples(static_cast<vtkIdType>(pointCount));
        for (std::size_t pointIndex = 0; pointIndex < pointCount; ++pointIndex)
        {
            colors->SetTypedTuple(static_cast<vtkIdType>(pointIndex), &mesh.rgb[pointIndex * 3U]);
        }
        polyData->GetPointData()->SetScalars(colors);
    }
    else if (!mesh.scalars.empty())
    {
        auto scalars = vtkSmartPointer<vtkFloatArray>::New();
        scalars->SetName("Scalar");
        scalars->SetNumberOfComponents(1);
        scalars->SetNumberOfTuples(static_cast<vtkIdType>(pointCount));
        for (std::size_t pointIndex = 0; pointIndex < pointCount; ++pointIndex)
        {
            scalars->SetValue(static_cast<vtkIdType>(pointIndex), mesh.scalars[pointIndex]);
        }
        polyData->GetPointData()->SetScalars(scalars);
    }

    return polyData;
}
}

VtkViewBackend::VtkViewBackend(QWidget* parent)
    : QWidget(parent)
    , m_widget(new VtkViewWidget(this))
    , m_actionZoomIn(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-zoom-in-48.png")),
                                 tr("Zoom In"),
                                 this))
    , m_actionZoomOut(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-zoom-out-48.png")),
                                  tr("Zoom Out"),
                                  this))
    , m_actionResetView(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-refresh-48.png")),
                                    tr("Reset View"),
                                    this))
    , m_actionRotationSeparator(new QAction(this))
    , m_actionRotateLeft(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-chevron-left-48.png")),
                                     tr("Rotate Left"),
                                     this))
    , m_actionRotateRight(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-chevron-right-48.png")),
                                      tr("Rotate Right"),
                                      this))
    , m_actionRotateUp(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-chevron-up-48.png")),
                                   tr("Rotate Up"),
                                   this))
    , m_actionRotateDown(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-chevron-down-48.png")),
                                     tr("Rotate Down"),
                                     this))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_widget);

    m_actionRotationSeparator->setSeparator(true);
    m_widget->setPointInspectionEnabled(true);
    connect(m_widget, &VtkViewWidget::hoverInfoChanged, this, &VtkViewBackend::hoverInfoChanged);
    connect(m_actionZoomIn, &QAction::triggered, this, [this]()
    {
        m_widget->zoomCamera(1.25);
    });
    connect(m_actionZoomOut, &QAction::triggered, this, [this]()
    {
        m_widget->zoomCamera(0.8);
    });
    connect(m_actionResetView, &QAction::triggered, this, &VtkViewBackend::resetView);
    connect(m_actionRotateLeft, &QAction::triggered, this, [this]()
    {
        m_widget->rotateCamera(15.0, 0.0);
    });
    connect(m_actionRotateRight, &QAction::triggered, this, [this]()
    {
        m_widget->rotateCamera(-15.0, 0.0);
    });
    connect(m_actionRotateUp, &QAction::triggered, this, [this]()
    {
        m_widget->rotateCamera(0.0, -15.0);
    });
    connect(m_actionRotateDown, &QAction::triggered, this, [this]()
    {
        m_widget->rotateCamera(0.0, 15.0);
    });
}

void VtkViewBackend::setRangeFrame(const RangeFrame& frame)
{
    // Structured range data enters the 3D backend as a surface reconstruction request.
    m_widget->setRangeFrame(frame);
    m_statusIsPointCloud = false;
    m_statusSummary = tr("Surface %1x%2")
        .arg(frame.width)
        .arg(frame.height);
}

void VtkViewBackend::setRangeFrame(RangeFrame&& frame)
{
    if (!frame.isValid())
    {
        clearData();
        return;
    }

    const int width = frame.width;
    const int height = frame.height;
    m_widget->setRangeFrame(std::move(frame));
    m_statusIsPointCloud = false;
    m_statusSummary = tr("Surface %1x%2")
        .arg(width)
        .arg(height);
}

void VtkViewBackend::setPointCloud(const PointCloudData& cloud)
{
    if (!cloud.isValid())
    {
        clearData();
        return;
    }

    // Point clouds bypass surface generation and go straight into the VTK point path.
    m_widget->setPointCloud(cloud);

    const std::size_t pointCount = cloud.xyz.size() / 3U;
    if (!m_statusIsPointCloud || m_statusPointCount != pointCount)
    {
        m_statusSummary = tr("Point cloud %1 pts")
            .arg(pointCount);
        m_statusPointCount = pointCount;
        m_statusIsPointCloud = true;
    }
}

void VtkViewBackend::setPointCloud(PointCloudData&& cloud)
{
    if (!cloud.isValid())
    {
        clearData();
        return;
    }

    // Point clouds bypass surface generation and go straight into the VTK point path.
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    m_widget->setPointCloud(std::move(cloud));

    if (!m_statusIsPointCloud || m_statusPointCount != pointCount)
    {
        m_statusSummary = tr("Point cloud %1 pts")
            .arg(pointCount);
        m_statusPointCount = pointCount;
        m_statusIsPointCloud = true;
    }
}

void VtkViewBackend::setSurfaceMesh(const SurfaceMeshData& mesh)
{
    vtkSmartPointer<vtkPolyData> polyData = toPolyData(mesh);
    if (polyData == nullptr)
    {
        clearData();
        return;
    }

    m_widget->setPolyData(polyData);
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = tr("Surface mesh %1 pts / %2 tris")
        .arg(mesh.xyz.size() / 3U)
        .arg(mesh.triangles.size() / 3U);
}

void VtkViewBackend::setSurfaceMesh(SurfaceMeshData&& mesh)
{
    setSurfaceMesh(static_cast<const SurfaceMeshData&>(mesh));
}

void VtkViewBackend::setInitialViewHint(std::optional<InitialView3D> view)
{
    m_widget->setInitialViewHint(std::move(view));
}

bool VtkViewBackend::loadGeometryFile(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    if (!canLoadGeometryFile(filePath))
    {
        return false;
    }

    emit loadingStarted();

    auto* watcher = new QFutureWatcher<vtkSmartPointer<vtkPolyData>>(this);
    connect(watcher, &QFutureWatcher<vtkSmartPointer<vtkPolyData>>::finished, this, [this, watcher, filePath]()
    {
        vtkSmartPointer<vtkPolyData> polyData = watcher->result();
        watcher->deleteLater();

        if (polyData == nullptr || polyData->GetNumberOfPoints() == 0)
        {
            emit loadingFinished(false);
            return;
        }

        m_widget->setInitialViewHint(std::nullopt);
        m_widget->setPolyData(polyData);
        m_statusIsPointCloud = false;
        m_statusSummary = tr("Geometry %1 pts / %2 cells")
            .arg(polyData->GetNumberOfPoints())
            .arg(polyData->GetNumberOfCells());

        emit loadingFinished(true);
    });

    auto future = QtConcurrent::run([filePath, suffix]() -> vtkSmartPointer<vtkPolyData>
    {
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
        return polyData;
    });

    watcher->setFuture(future);
    return true;
}

bool VtkViewBackend::canLoadGeometryFile(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    return suffix == "ply" || suffix == "stl" || suffix == "obj" || suffix == "vtp";
}

void VtkViewBackend::clearData()
{
    m_widget->clearData();
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = tr("No 3D frame");
}

void VtkViewBackend::resetView()
{
    m_widget->resetCamera();
}

void VtkViewBackend::setPointInspectionEnabled(const bool enabled)
{
    m_widget->setPointInspectionEnabled(enabled);
}

bool VtkViewBackend::isPointInspectionEnabled() const noexcept
{
    return m_widget->isPointInspectionEnabled();
}

QString VtkViewBackend::statusSummary() const
{
    return m_statusSummary.isEmpty() ? tr("No 3D frame") : m_statusSummary;
}

QAction* VtkViewBackend::actionZoomIn() const noexcept
{
    return m_actionZoomIn;
}

QAction* VtkViewBackend::actionZoomOut() const noexcept
{
    return m_actionZoomOut;
}

QAction* VtkViewBackend::actionResetView() const noexcept
{
    return m_actionResetView;
}

QAction* VtkViewBackend::actionRotationSeparator() const noexcept
{
    return m_actionRotationSeparator;
}

QAction* VtkViewBackend::actionRotateLeft() const noexcept
{
    return m_actionRotateLeft;
}

QAction* VtkViewBackend::actionRotateRight() const noexcept
{
    return m_actionRotateRight;
}

QAction* VtkViewBackend::actionRotateUp() const noexcept
{
    return m_actionRotateUp;
}

QAction* VtkViewBackend::actionRotateDown() const noexcept
{
    return m_actionRotateDown;
}
