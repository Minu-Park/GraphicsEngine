#include "VtkPolyDataGeometry.h"

#include "VtkSampleReading.h"
#include "data/GraphicsResourceAssembly.h"

#include <QFile>

#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkTriangleFilter.h>
#include <vtkType.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <exception>
#include <string>
#include <string_view>
#include <utility>

namespace
{
/** Recognizes legacy byte colors and explicitly named homogeneous typed RGB arrays. */
vtkDataArray* pointColors(vtkPointData* const pointData, const vtkIdType pointCount)
{
    vtkDataArray* named = nullptr;
    vtkDataArray* bytes = nullptr;
    for (int index = 0; index < pointData->GetNumberOfArrays(); ++index)
    {
        vtkDataArray* const array = pointData->GetArray(index);
        if (!array || array->GetNumberOfTuples() != pointCount || array->GetNumberOfComponents() < 3
            || array->GetNumberOfComponents() > 4)
            continue;
        const int type = array->GetDataType();
        const std::string_view name = array->GetName() ? array->GetName() : "";
        if (name == "RGB" || name == "RGBA")
        {
            if (type == VTK_UNSIGNED_CHAR || type == VTK_UNSIGNED_SHORT || type == VTK_UNSIGNED_INT
                || type == VTK_FLOAT || type == VTK_DOUBLE)
            {
                if (named == nullptr) named = array;
                continue;
            }
        }
        if (type == VTK_UNSIGNED_CHAR && bytes == nullptr) bytes = array;
    }
    return named != nullptr ? named : bytes;
}

/** Adds the coordinates, the colors and every array with one value for each point. */
GraphicsFrameError addPoints(GraphicsFrameAssembler& builder, const std::string& id, const std::string& groupId,
                             vtkPolyData& data, GraphicsPointSet& points)
{
    const vtkIdType pointCount = data.GetNumberOfPoints();
    if (pointCount <= 0 || pointCount > (std::numeric_limits<int>::max)()) return GraphicsFrameError::InvalidInput;
    points.pointCount = static_cast<std::size_t>(pointCount);
    vtkPointData* const pointData = data.GetPointData();
    vtkDataArray* const colors = pointColors(pointData, pointCount);

    // Later additions refer to the fields, so the list must not grow any more.
    std::vector<vtkDataArray*> arrays;
    for (int index = 0; index < pointData->GetNumberOfArrays(); ++index)
    {
        vtkDataArray* const array = pointData->GetArray(index);
        if (!array || array == colors || array->GetNumberOfTuples() != pointCount || array->GetNumberOfComponents() != 1)
            continue;
        ScalarField field;
        const char* const name = array->GetName();
        field.name = name && *name ? name : ("scalar_" + std::to_string(index));
        // Another array of the file may already use this name; every field gets a name of its own.
        while (std::any_of(points.scalarFields.begin(), points.scalarFields.end(),
                           [&field](const ScalarField& other) { return other.name == field.name; }))
            field.name += '_';
        field.descriptor = {
            "geometry." + field.name,
            field.name,
            "",
            MeasurementValueDomain::Decoded,
            MeasurementSampleKind::Point,
            static_cast<std::uint8_t>(std::clamp(array->GetDataTypeSize() * 8, 0, 255))};
        points.scalarFields.push_back(std::move(field));
        arrays.push_back(array);
    }

    GraphicsResourceSamples samples(builder, id, groupId, points);
    if (const auto error = GraphicsVtkSamples::addVtkSamples(builder, samples, *data.GetPoints()->GetData(),
            {{GraphicsChannelRole::CoordinateA, &points.x.samples}, {GraphicsChannelRole::CoordinateB, &points.y.samples},
             {GraphicsChannelRole::CoordinateC, &points.z.samples}});
        error != GraphicsFrameError::NoError)
        return error;
    if (colors != nullptr)
        if (const auto error = GraphicsVtkSamples::addVtkSamples(builder, samples, *colors,
                {{GraphicsChannelRole::Red, &points.color.red}, {GraphicsChannelRole::Green, &points.color.green},
                 {GraphicsChannelRole::Blue, &points.color.blue}});
            error != GraphicsFrameError::NoError)
            return error;
    for (std::size_t index = 0U; index < arrays.size(); ++index)
        if (const auto error = GraphicsVtkSamples::addVtkSamples(builder, samples, *arrays[index],
                {{GraphicsChannelRole::Unknown, &points.scalarFields[index].values.samples}});
            error != GraphicsFrameError::NoError)
            return error;
    return GraphicsFrameError::NoError;
}

GraphicsResult<GraphicsSpan<std::uint32_t>> copyTriangles(GraphicsFrameAssembler& builder, vtkPolyData* data)
{
    vtkCellArray* cells = data->GetPolys();
    if (!cells)
    {
        return GraphicsFrameError::InvalidInput;
    }
    std::size_t triangleCount = 0U;
    cells->InitTraversal();
    vtkIdType count = 0;
    const vtkIdType* points = nullptr;
    while (cells->GetNextCell(count, points))
    {
        if (count == 3 && points != nullptr)
        {
            if (triangleCount == static_cast<std::size_t>((std::numeric_limits<int>::max)()))
            {
                return GraphicsFrameError::Capacity;
            }
            ++triangleCount;
        }
    }
    if (triangleCount == 0U)
    {
        return GraphicsFrameError::InvalidInput;
    }
    auto region = builder.reserve<std::uint32_t>(triangleCount * 3U);
    if (!region) return region.error();
    std::size_t writeIndex = 0U;
    cells->InitTraversal();
    while (cells->GetNextCell(count, points))
    {
        if (count != 3 || points == nullptr)
        {
            continue;
        }
        region.value()[writeIndex++] = static_cast<std::uint32_t>(points[0]);
        region.value()[writeIndex++] = static_cast<std::uint32_t>(points[1]);
        region.value()[writeIndex++] = static_cast<std::uint32_t>(points[2]);
    }
    return builder.seal(std::move(region).value());
}
}

GraphicsFrameError VtkPolyDataGeometry::addPointCloud(
    GraphicsFrameAssembler& builder, const std::string& id, const std::string& displayName, const std::string& groupId,
    vtkPolyData* const data, const GraphicsLengthUnit unit)
{
    if (data == nullptr || data->GetPoints() == nullptr) return GraphicsFrameError::InvalidInput;
    PointCloudData cloud;
    cloud.lengthUnit = unit;
    if (const auto error = addPoints(builder, id, groupId, *data, cloud); error != GraphicsFrameError::NoError)
        return error;
    builder.addPointCloud(id, std::move(cloud), displayName, groupId);
    return GraphicsFrameError::NoError;
}

namespace
{
bool validCellTopology(vtkCellArray* cells, const vtkIdType pointCount)
{
    if (cells == nullptr)
    {
        return false;
    }
    const vtkIdType cellCount = cells->GetNumberOfCells();
    vtkDataArray* offsets = cells->GetOffsetsArray();
    vtkDataArray* connectivity = cells->GetConnectivityArray();
    if (offsets == nullptr || connectivity == nullptr || offsets->GetNumberOfValues() < 1)
    {
        return cellCount == 0;
    }
    if (offsets->GetNumberOfValues() != cellCount + 1)
    {
        return false;
    }
    const vtkIdType connectionCount = connectivity->GetNumberOfValues();
    auto offsetAt = [&](const vtkIdType index) -> double {
        return offsets->GetTuple1(index);
    };
    if (offsetAt(0) != 0.0)
    {
        return false;
    }
    for (vtkIdType cell = 0; cell < cellCount; ++cell)
    {
        const double startValue = offsetAt(cell);
        const double endValue = offsetAt(cell + 1);
        if (!std::isfinite(startValue) || !std::isfinite(endValue)
            || startValue < 0.0 || endValue < startValue
            || endValue > static_cast<double>(connectionCount))
        {
            return false;
        }
        const auto start = static_cast<vtkIdType>(startValue);
        const auto end = static_cast<vtkIdType>(endValue);
        if (static_cast<double>(start) != startValue || static_cast<double>(end) != endValue)
        {
            return false;
        }
        for (vtkIdType slot = start; slot < end; ++slot)
        {
            const double id = connectivity->GetTuple1(slot);
            if (!std::isfinite(id) || id < 0.0 || id >= static_cast<double>(pointCount)
                || static_cast<double>(static_cast<vtkIdType>(id)) != id)
            {
                return false;
            }
        }
    }
    return true;
}

bool validPolyDataTopology(vtkPolyData* data)
{
    if (data == nullptr || data->GetPoints() == nullptr)
    {
        return false;
    }
    const vtkIdType pointCount = data->GetNumberOfPoints();
    vtkDataArray* coordinates = data->GetPoints()->GetData();
    if (pointCount <= 0 || coordinates == nullptr
        || coordinates->GetNumberOfTuples() != pointCount
        || coordinates->GetNumberOfComponents() != 3)
    {
        return false;
    }
    if (data->GetNumberOfPolys() > 0 || data->GetPolys() != nullptr)
    {
        if (!validCellTopology(data->GetPolys(), pointCount))
        {
            return false;
        }
    }
    if (data->GetNumberOfStrips() > 0 || data->GetStrips() != nullptr)
    {
        if (!validCellTopology(data->GetStrips(), pointCount))
        {
            return false;
        }
    }
    return true;
}
} // namespace

GraphicsFrameError VtkPolyDataGeometry::addSurface(
    GraphicsFrameAssembler& builder, const std::string& id, const std::string& displayName, const std::string& groupId,
    vtkPolyData* const data, const GraphicsLengthUnit unit)
{
    if (data == nullptr || data->GetNumberOfPoints() <= 0
        || (data->GetNumberOfPolys() == 0 && data->GetNumberOfStrips() == 0)
        || !validPolyDataTopology(data))
    {
        return GraphicsFrameError::InvalidInput;
    }

    auto triangulator = vtkSmartPointer<vtkTriangleFilter>::New();
    triangulator->SetInputData(data);
    try
    {
        triangulator->Update();
    }
    catch (const std::exception&)
    {
        return GraphicsFrameError::InvalidInput;
    }
    vtkPolyData* triangles = triangulator->GetOutput();
    if (!triangles || triangles->GetNumberOfPoints() <= 0 || triangles->GetNumberOfPolys() <= 0)
    {
        return GraphicsFrameError::InvalidInput;
    }

    auto indices = copyTriangles(builder, triangles);
    if (!indices) return indices.error();

    SurfaceMeshData surface;
    surface.lengthUnit = unit;
    if (const auto error = addPoints(builder, id, groupId, *triangles, surface); error != GraphicsFrameError::NoError)
        return error;
    addGraphicsTriangles(builder, id, groupId, indices.value(), surface);
    builder.addSurface(id, std::move(surface), displayName, groupId);
    return GraphicsFrameError::NoError;
}

bool VtkPolyDataGeometry::plyHeaderDeclaresPointCloud(const QString& filePath)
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
