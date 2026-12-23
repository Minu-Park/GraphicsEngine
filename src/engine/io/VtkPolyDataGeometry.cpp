#include "VtkPolyDataGeometry.h"

#include "engine/GraphicsFrameInternals.h"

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
#include <utility>

namespace
{
GraphicsResult<GraphicsSpan<float>> copyPoints(GraphicsFrameAssembler& builder, vtkPolyData* data)
{
    const vtkIdType pointCount = data->GetNumberOfPoints();
    if (pointCount <= 0
        || static_cast<std::size_t>(pointCount) > (std::numeric_limits<std::size_t>::max)() / 3U)
    {
        return GraphicsFrameError::InvalidInput;
    }
    auto region = builder.reserve<float>(static_cast<std::size_t>(pointCount) * 3U);
    if (!region) return region.error();
    for (vtkIdType point = 0; point < pointCount; ++point)
    {
        double coordinates[3]{};
        data->GetPoint(point, coordinates);
        const std::size_t base = static_cast<std::size_t>(point) * 3U;
        region.value()[base] = static_cast<float>(coordinates[0]);
        region.value()[base + 1U] = static_cast<float>(coordinates[1]);
        region.value()[base + 2U] = static_cast<float>(coordinates[2]);
    }
    return builder.seal(std::move(region).value());
}

GraphicsFrameError appendPointColors(
    GraphicsFrameAssembler& builder,
    vtkPointData* pointData,
    const vtkIdType pointCount,
    GraphicsSpan<std::uint8_t>& colors,
    vtkDataArray*& colorArray)
{
    colorArray = nullptr;
    if (!pointData)
    {
        return GraphicsFrameError::None;
    }

    for (int index = 0; index < pointData->GetNumberOfArrays(); ++index)
    {
        vtkDataArray* array = pointData->GetArray(index);
        if (!array || array->GetNumberOfTuples() != pointCount
            || array->GetNumberOfComponents() < 3
            || array->GetNumberOfComponents() > 4
            || array->GetDataType() != VTK_UNSIGNED_CHAR)
        {
            continue;
        }

        if (static_cast<std::size_t>(pointCount) > (std::numeric_limits<std::size_t>::max)() / 3U)
        {
            return GraphicsFrameError::InvalidInput;
        }
        auto region = builder.reserve<std::uint8_t>(static_cast<std::size_t>(pointCount) * 3U);
        if (!region) return region.error();
        for (vtkIdType point = 0; point < pointCount; ++point)
        {
            const std::size_t base = static_cast<std::size_t>(point) * 3U;
            region.value()[base] = static_cast<std::uint8_t>(array->GetComponent(point, 0));
            region.value()[base + 1U] = static_cast<std::uint8_t>(array->GetComponent(point, 1));
            region.value()[base + 2U] = static_cast<std::uint8_t>(array->GetComponent(point, 2));
        }
        colors = builder.seal(std::move(region).value());
        colorArray = array;
        return GraphicsFrameError::None;
    }
    return GraphicsFrameError::None;
}

GraphicsFrameError appendScalarFields(
    GraphicsFrameAssembler& builder,
    vtkPointData* pointData,
    const vtkIdType pointCount,
    const vtkDataArray* colorArray,
    const vtkDataArray* excludedScalarArray,
    std::vector<ScalarField>& fields)
{
    if (!pointData)
    {
        return GraphicsFrameError::None;
    }

    for (int index = 0; index < pointData->GetNumberOfArrays(); ++index)
    {
        vtkDataArray* array = pointData->GetArray(index);
        if (!array || array == colorArray || array == excludedScalarArray
            || array->GetNumberOfTuples() != pointCount
            || array->GetNumberOfComponents() != 1)
        {
            continue;
        }

        ScalarField field;
        const char* name = array->GetName();
        field.name = name && *name ? name : ("scalar_" + std::to_string(index));
        const int bitsPerSample = std::clamp(array->GetDataTypeSize() * 8, 0, 255);
        field.descriptor = {
            "geometry." + field.name,
            field.name,
            "",
            MeasurementValueDomain::Decoded,
            MeasurementSampleKind::Point,
            static_cast<std::uint8_t>(bitsPerSample)};
        auto region = builder.reserve<float>(static_cast<std::size_t>(pointCount));
        if (!region) return region.error();
        for (vtkIdType point = 0; point < pointCount; ++point)
        {
            region.value()[static_cast<std::size_t>(point)] =
                static_cast<float>(array->GetComponent(point, 0));
        }
        field.values = builder.seal(std::move(region).value());
        fields.push_back(std::move(field));
    }
    return GraphicsFrameError::None;
}

GraphicsFrameError appendHeight(
    GraphicsFrameAssembler& builder,
    vtkPointData* pointData,
    const vtkIdType pointCount,
    GraphicsSpan<float>& scalars,
    vtkDataArray*& heightArray)
{
    heightArray = nullptr;
    if (!pointData)
    {
        return GraphicsFrameError::None;
    }
    vtkDataArray* array = pointData->GetArray("Height");
    if (!array || array->GetNumberOfTuples() != pointCount
        || array->GetNumberOfComponents() != 1)
    {
        return GraphicsFrameError::None;
    }
    auto region = builder.reserve<float>(static_cast<std::size_t>(pointCount));
    if (!region) return region.error();
    for (vtkIdType point = 0; point < pointCount; ++point)
    {
        region.value()[static_cast<std::size_t>(point)] = static_cast<float>(
            array->GetComponent(point, 0));
    }
    scalars = builder.seal(std::move(region).value());
    heightArray = array;
    return GraphicsFrameError::None;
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
            if (triangleCount > (std::numeric_limits<std::size_t>::max)() / 3U - 1U)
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

GraphicsResult<PointCloudData> VtkPolyDataGeometry::pointCloudFrom(
    GraphicsFrameAssembler& builder,
    vtkPolyData* data)
{
    if (data == nullptr || data->GetNumberOfPoints() <= 0)
    {
        return GraphicsFrameError::InvalidInput;
    }

    auto xyz = copyPoints(builder, data);
    if (!xyz) return xyz.error();

    PointCloudData cloud;
    cloud.xyz = std::move(xyz).value();
    vtkDataArray* colorArray = nullptr;
    if (const auto err = appendPointColors(
            builder, data->GetPointData(), data->GetNumberOfPoints(), cloud.rgb, colorArray);
        err != GraphicsFrameError::None)
    {
        return err;
    }
    if (const auto err = appendScalarFields(
            builder, data->GetPointData(), data->GetNumberOfPoints(), colorArray, nullptr, cloud.scalarFields);
        err != GraphicsFrameError::None)
    {
        return err;
    }
    if (!cloud.isValid()) return GraphicsFrameError::InvalidInput;
    return cloud;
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

GraphicsResult<SurfaceMeshData> VtkPolyDataGeometry::surfaceMeshFrom(
    GraphicsFrameAssembler& builder,
    vtkPolyData* data)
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

    auto xyz = copyPoints(builder, triangles);
    if (!xyz) return xyz.error();
    auto indices = copyTriangles(builder, triangles);
    if (!indices) return indices.error();

    SurfaceMeshData mesh;
    mesh.xyz = std::move(xyz).value();
    mesh.triangles = std::move(indices).value();
    vtkDataArray* colorArray = nullptr;
    if (const auto err = appendPointColors(
            builder, triangles->GetPointData(), triangles->GetNumberOfPoints(), mesh.rgb, colorArray);
        err != GraphicsFrameError::None)
    {
        return err;
    }
    vtkDataArray* heightArray = nullptr;
    if (const auto err = appendHeight(
            builder, triangles->GetPointData(), triangles->GetNumberOfPoints(), mesh.scalars, heightArray);
        err != GraphicsFrameError::None)
    {
        return err;
    }
    if (const auto err = appendScalarFields(
            builder, triangles->GetPointData(), triangles->GetNumberOfPoints(), colorArray,
            heightArray, mesh.scalarFields);
        err != GraphicsFrameError::None)
    {
        return err;
    }
    if (!mesh.isValid()) return GraphicsFrameError::InvalidInput;
    return mesh;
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
