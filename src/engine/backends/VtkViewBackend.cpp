#include "VtkViewBackend.h"
#include "engine/GraphicsImageScalar.h"

#include "engine/io/VtkPolyDataGeometry.h"
#include "graphics/vtk/VtkViewWidget.h"

#include <QAction>
#include <QFileInfo>
#include <QFile>
#include <QIcon>
#include <QVBoxLayout>
#include <QtGlobal>

#include <vtkOBJReader.h>
#include <vtkPLYReader.h>
#include <vtkPolyData.h>
#include <vtkSTLReader.h>

#include <utility>
#include <vtkXMLPolyDataReader.h>
#include <QtConcurrent/QtConcurrentRun>
#include <QFutureWatcher>

namespace
{
struct GeometryLoadResult
{
    vtkSmartPointer<vtkPolyData> polyData;
    vtkSmartPointer<vtkPolyData> sourcePolyData;
    VtkViewBackend::GeometryFileKind kind = VtkViewBackend::GeometryFileKind::None;
};

[[nodiscard]] bool isPointOnlyPolyData(vtkPolyData* polyData) noexcept
{
    return polyData != nullptr
        && polyData->GetNumberOfPoints() > 0
        && polyData->GetNumberOfPolys() == 0
        && polyData->GetNumberOfStrips() == 0
        && polyData->GetNumberOfLines() == 0;
}

[[nodiscard]] bool plyHeaderDeclaresPointCloud(const QString& filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return false;
    }

    bool hasRangeGrid = false;
    bool declaresNonMesh = false;
    while (!file.atEnd())
    {
        const QByteArray line = file.readLine(4096).trimmed();
        if (line == "end_header")
        {
            break;
        }
        if (line == "element range_grid" || line.startsWith("element range_grid "))
        {
            hasRangeGrid = true;
        }
        else if (line == "obj_info is_mesh 0")
        {
            declaresNonMesh = true;
        }
    }

    return hasRangeGrid || declaresNonMesh;
}

[[nodiscard]] VtkViewBackend::GeometryFileKind classifyGeometry(vtkPolyData* polyData,
                                                               const bool forcePointCloud) noexcept
{
    if (polyData == nullptr || polyData->GetNumberOfPoints() <= 0)
    {
        return VtkViewBackend::GeometryFileKind::None;
    }

    return (forcePointCloud || isPointOnlyPolyData(polyData))
        ? VtkViewBackend::GeometryFileKind::PointCloud
        : VtkViewBackend::GeometryFileKind::Surface;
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
    , m_actionRotateLeft(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-arrow-48-3.png")),
                                     tr("Rotate Left"),
                                     this))
    , m_actionRotateRight(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-arrow-48-2.png")),
                                      tr("Rotate Right"),
                                      this))
    , m_actionRotateUp(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-collapse-arrow-48.png")),
                                   tr("Rotate Up"),
                                   this))
    , m_actionRotateDown(new QAction(QIcon(QStringLiteral(":/Resources/Icons/icons8-expand-arrow-48.png")),
                                     tr("Rotate Down"),
                                     this))
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_widget);

    m_actionRotationSeparator->setSeparator(true);
    m_widget->setPointInspectionEnabled(true);
    connect(m_widget, &VtkViewWidget::hoverInfoChanged, this, &VtkViewBackend::hoverInfoChanged);
    connect(m_widget, &VtkViewWidget::renderFinished, this, &VtkViewBackend::renderFinished);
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

void VtkViewBackend::setScalarImage(const GraphicsImage& image)
{
    if (!graphicsImageCanFormSurface(image)) { clearData(); return; }
    cancelGeometryLoad();
    m_loadedSourcePolyData = nullptr;
    m_widget->setScalarImage(image);
    m_statusIsPointCloud = false;
    m_statusSummary = tr("%1x%2 (X/Y pixels, Z value)").arg(image.width).arg(image.height);
}

void VtkViewBackend::setRangeFrame(const RangeFrame& frame)
{
    // Match the rvalue overload: VtkViewWidget throws for an invalid frame,
    // and an exception must not escape into the Qt event loop.
    if (!frame.isValid())
    {
        clearData();
        return;
    }

    // Structured range data enters the 3D backend as a surface reconstruction request.
    cancelGeometryLoad();
    m_loadedSourcePolyData = nullptr;
    m_widget->setRangeFrame(frame);
    m_statusIsPointCloud = false;
    m_statusSummary = tr("%1x%2")
        .arg(frame.width)
        .arg(frame.height);
}

void VtkViewBackend::whenPresented(std::function<void()> completion)
{
    if (m_widget != nullptr)
    {
        m_widget->whenRendered(std::move(completion));
    }
    else if (completion)
    {
        completion();
    }
}

void VtkViewBackend::setRangeFrame(RangeFrame&& frame)
{
    if (!frame.isValid())
    {
        clearData();
        return;
    }

    cancelGeometryLoad();
    m_loadedSourcePolyData = nullptr;
    const int width = frame.width;
    const int height = frame.height;
    m_widget->setRangeFrame(std::move(frame));
    m_statusIsPointCloud = false;
    m_statusSummary = tr("%1x%2")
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
    cancelGeometryLoad();
    m_loadedSourcePolyData = nullptr;
    m_widget->setPointCloud(cloud);

    const std::size_t pointCount = cloud.xyz.size() / 3U;
    if (!m_statusIsPointCloud || m_statusPointCount != pointCount)
    {
        m_statusSummary = tr("%1 pts")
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
    cancelGeometryLoad();
    m_loadedSourcePolyData = nullptr;
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    m_widget->setPointCloud(std::move(cloud));

    if (!m_statusIsPointCloud || m_statusPointCount != pointCount)
    {
        m_statusSummary = tr("%1 pts")
            .arg(pointCount);
        m_statusPointCount = pointCount;
        m_statusIsPointCloud = true;
    }
}

void VtkViewBackend::setPointCloud(PointCloudData&& cloud,
                                   std::shared_ptr<const RangeFrame> source,
                                   std::vector<std::size_t> rowPointStarts)
{
    if (!cloud.isValid())
    {
        clearData();
        return;
    }

    cancelGeometryLoad();
    m_loadedSourcePolyData = nullptr;
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    m_widget->setPointCloud(std::move(cloud), std::move(source), std::move(rowPointStarts));

    if (!m_statusIsPointCloud || m_statusPointCount != pointCount)
    {
        m_statusSummary = tr("%1 pts")
            .arg(pointCount);
        m_statusPointCount = pointCount;
        m_statusIsPointCloud = true;
    }
}

void VtkViewBackend::setSurfaceMesh(const SurfaceMeshData& mesh)
{
    if (!mesh.isValid())
    {
        clearData();
        return;
    }

    cancelGeometryLoad();
    m_loadedSourcePolyData = nullptr;
    m_widget->setSurfaceMesh(mesh);
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = tr("%1 pts / %2 tris")
        .arg(mesh.xyz.size() / 3U)
        .arg(mesh.triangles.size() / 3U);
}

void VtkViewBackend::setSurfaceMesh(SurfaceMeshData&& mesh)
{
    if (!mesh.isValid())
    {
        clearData();
        return;
    }

    cancelGeometryLoad();
    m_loadedSourcePolyData = nullptr;
    const std::size_t pointCount = mesh.xyz.size() / 3U;
    const std::size_t triangleCount = mesh.triangles.size() / 3U;
    m_widget->setSurfaceMesh(std::move(mesh));
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = tr("%1 pts / %2 tris")
        .arg(pointCount)
        .arg(triangleCount);
}

void VtkViewBackend::setSurfaceRenderOptions(const SurfaceRenderOptions& options)
{
    m_widget->setSurfaceRenderOptions(options);
}

const SurfaceRenderOptions& VtkViewBackend::surfaceRenderOptions() const noexcept
{
    return m_widget->surfaceRenderOptions();
}

void VtkViewBackend::setPointCloudRenderOptions(const PointCloudRenderOptions& options)
{
    m_widget->setPointCloudRenderOptions(options);
}

const PointCloudRenderOptions& VtkViewBackend::pointCloudRenderOptions() const noexcept
{
    return m_widget->pointCloudRenderOptions();
}

void VtkViewBackend::setInitialViewHint(std::optional<InitialView3D> view)
{
    m_widget->setInitialViewHint(std::move(view));
}

std::optional<PointCloudData> VtkViewBackend::currentPointCloudData() const
{
    if (!m_statusIsPointCloud)
    {
        return std::nullopt;
    }
    return VtkPolyDataGeometry::pointCloudFrom(m_loadedSourcePolyData);
}

std::optional<SurfaceMeshData> VtkViewBackend::currentSurfaceMeshData() const
{
    if (m_statusIsPointCloud)
    {
        return std::nullopt;
    }
    return VtkPolyDataGeometry::surfaceMeshFrom(m_loadedSourcePolyData);
}

QImage VtkViewBackend::captureImage() const
{
    return m_widget->captureImage();
}

bool VtkViewBackend::loadGeometryFile(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    if (!canLoadGeometryFile(filePath))
    {
        return false;
    }

    cancelGeometryLoad();
    const std::uint64_t loadSerial = ++m_geometryLoadSerial;
    m_activeGeometryLoadToken = loadSerial;
    emit loadingStarted(loadSerial);

    auto* watcher = new QFutureWatcher<GeometryLoadResult>(this);
    connect(watcher, &QFutureWatcher<GeometryLoadResult>::finished, this, [this, watcher, loadSerial]()
    {
        if (loadSerial != m_geometryLoadSerial)
        {
            watcher->deleteLater();
            return;
        }

        GeometryLoadResult result = watcher->result();
        watcher->deleteLater();

        if (result.kind == GeometryFileKind::None || result.polyData == nullptr)
        {
            m_activeGeometryLoadToken.reset();
            emit loadingFinished(loadSerial, GeometryLoadStatus::Failure, GeometryFileKind::None, 0, 0);
            return;
        }

        const qint64 pointCount = result.polyData->GetNumberOfPoints();
        const qint64 cellCount = result.polyData->GetNumberOfCells();
        m_loadedSourcePolyData = result.sourcePolyData;
        m_widget->setInitialViewHint(std::nullopt);
        m_widget->setPolyData(result.polyData,
                              result.kind == GeometryFileKind::PointCloud
                                  ? VtkViewWidget::PolyDataRenderPath::PointCloud
                                  : VtkViewWidget::PolyDataRenderPath::Surface);
        m_statusIsPointCloud = (result.kind == GeometryFileKind::PointCloud);
        m_statusPointCount = static_cast<std::size_t>(pointCount);
        m_statusSummary = m_statusIsPointCloud
            ? tr("%1 pts").arg(pointCount)
            : tr("%1 pts / %2 cells").arg(pointCount).arg(cellCount);

        m_activeGeometryLoadToken.reset();
        emit loadingFinished(loadSerial, GeometryLoadStatus::Success, result.kind, pointCount, cellCount);
    });

    auto future = QtConcurrent::run([filePath, suffix]() -> GeometryLoadResult
    {
        GeometryLoadResult result;
        bool forcePointCloud = false;
        if (suffix == "ply")
        {
            forcePointCloud = plyHeaderDeclaresPointCloud(filePath);
            auto plyReader = vtkSmartPointer<vtkPLYReader>::New();
            plyReader->SetFileName(filePath.toUtf8().constData());
            plyReader->Update();
            result.polyData = plyReader->GetOutput();
        }
        else if (suffix == "stl")
        {
            auto stlReader = vtkSmartPointer<vtkSTLReader>::New();
            stlReader->SetFileName(filePath.toUtf8().constData());
            stlReader->Update();
            result.polyData = stlReader->GetOutput();
        }
        else if (suffix == "obj")
        {
            auto objReader = vtkSmartPointer<vtkOBJReader>::New();
            objReader->SetFileName(filePath.toUtf8().constData());
            objReader->Update();
            result.polyData = objReader->GetOutput();
        }
        else if (suffix == "vtp")
        {
            auto xmlReader = vtkSmartPointer<vtkXMLPolyDataReader>::New();
            xmlReader->SetFileName(filePath.toUtf8().constData());
            xmlReader->Update();
            result.polyData = xmlReader->GetOutput();
        }
        result.kind = classifyGeometry(result.polyData, forcePointCloud);
        if (result.kind != GeometryFileKind::None)
        {
            result.sourcePolyData = vtkSmartPointer<vtkPolyData>::New();
            result.sourcePolyData->ShallowCopy(result.polyData);
        }
        return result;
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
    cancelGeometryLoad();
    m_loadedSourcePolyData = nullptr;
    m_widget->clearData();
    m_statusIsPointCloud = false;
    m_statusPointCount = 0;
    m_statusSummary = tr("No 3D frame");
}

void VtkViewBackend::cancelGeometryLoad()
{
    ++m_geometryLoadSerial;
    if (!m_activeGeometryLoadToken.has_value())
    {
        return;
    }

    const std::uint64_t token = *m_activeGeometryLoadToken;
    m_activeGeometryLoadToken.reset();
    emit loadingFinished(token, GeometryLoadStatus::Cancelled, GeometryFileKind::None, 0, 0);
}

std::optional<GraphicsCameraState> VtkViewBackend::cameraState() const
{
    return m_widget->cameraState();
}

void VtkViewBackend::adjustCamera(double azimuthDegrees, double elevationDegrees, double dollyFactor)
{
    if (azimuthDegrees != 0 || elevationDegrees != 0) m_widget->rotateCamera(azimuthDegrees, elevationDegrees);
    if (dollyFactor != 1) m_widget->zoomCamera(dollyFactor);
}

bool VtkViewBackend::setCameraState(const GraphicsCameraState& state) { return m_widget->setCameraState(state); }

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

void VtkViewBackend::setDiagnosticsEnabled(bool enabled) { m_widget->setDiagnosticsEnabled(enabled); }
QJsonObject VtkViewBackend::diagnosticRenderTiming() const { return m_widget->diagnosticRenderTiming(); }
void VtkViewBackend::appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const { m_widget->appendDiagnosticBuffers(buffers); }
