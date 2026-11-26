#include "VtkPolyDataGeometry.h"

#include "engine/GraphicsFrameBuilder.h"

#include <QFile>

#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkPointData.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkTriangleFilter.h>
#include <vtkType.h>

#include <algorithm>
#include <string>
#include <utility>

namespace
{
GraphicsSpan<float> copyPoints(GraphicsFrameBuilder& builder, vtkPolyData* data)
{
    const vtkIdType pointCount = data->GetNumberOfPoints();
    auto region = builder.reserve<float>(static_cast<std::size_t>(pointCount) * 3U);
    if (!region) return {};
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

void appendPointColors(
    GraphicsFrameBuilder& builder,
    vtkPointData* pointData,
    const vtkIdType pointCount,
    GraphicsSpan<std::uint8_t>& colors,
    vtkDataArray*& colorArray)
{
    colorArray = nullptr;
    if (!pointData)
    {
        return;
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

        auto region = builder.reserve<std::uint8_t>(static_cast<std::size_t>(pointCount) * 3U);
        if (!region) return;
        for (vtkIdType point = 0; point < pointCount; ++point)
        {
            const std::size_t base = static_cast<std::size_t>(point) * 3U;
            region.value()[base] = static_cast<std::uint8_t>(array->GetComponent(point, 0));
            region.value()[base + 1U] = static_cast<std::uint8_t>(array->GetComponent(point, 1));
            region.value()[base + 2U] = static_cast<std::uint8_t>(array->GetComponent(point, 2));
        }
        colors = builder.seal(std::move(region).value());
        colorArray = array;
        return;
    }
}

void appendScalarFields(
    GraphicsFrameBuilder& builder,
    vtkPointData* pointData,
    const vtkIdType pointCount,
    const vtkDataArray* colorArray,
    const vtkDataArray* excludedScalarArray,
    std::vector<ScalarField>& fields)
{
    if (!pointData)
    {
        return;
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
        if (!region) continue;
        for (vtkIdType point = 0; point < pointCount; ++point)
        {
            region.value()[static_cast<std::size_t>(point)] =
                static_cast<float>(array->GetComponent(point, 0));
        }
        field.values = builder.seal(std::move(region).value());
        fields.push_back(std::move(field));
    }
}

vtkDataArray* appendHeight(GraphicsFrameBuilder& builder,
                           vtkPointData* pointData,
                           const vtkIdType pointCount,
                           GraphicsSpan<float>& scalars)
{
    if (!pointData)
    {
        return nullptr;
    }
    vtkDataArray* heightArray = pointData->GetArray("Height");
    if (!heightArray || heightArray->GetNumberOfTuples() != pointCount
        || heightArray->GetNumberOfComponents() != 1)
    {
        return nullptr;
    }
    auto region = builder.reserve<float>(static_cast<std::size_t>(pointCount));
    if (!region) return nullptr;
    for (vtkIdType point = 0; point < pointCount; ++point)
    {
        region.value()[static_cast<std::size_t>(point)] = static_cast<float>(
            heightArray->GetComponent(point, 0));
    }
    scalars = builder.seal(std::move(region).value());
    return heightArray;
}

GraphicsSpan<std::uint32_t> copyTriangles(GraphicsFrameBuilder& builder, vtkPolyData* data)
{
    vtkCellArray* cells = data->GetPolys();
    if (!cells)
    {
        return {};
    }
    std::vector<std::uint32_t> triangles;
    triangles.reserve(static_cast<std::size_t>(cells->GetNumberOfCells()) * 3U);
    cells->InitTraversal();
    vtkIdType count = 0;
    const vtkIdType* points = nullptr;
    while (cells->GetNextCell(count, points))
    {
        if (count != 3 || points == nullptr)
        {
            continue;
        }
        triangles.push_back(static_cast<std::uint32_t>(points[0]));
        triangles.push_back(static_cast<std::uint32_t>(points[1]));
        triangles.push_back(static_cast<std::uint32_t>(points[2]));
    }
    auto adopted = builder.adopt(std::move(triangles));
    return adopted ? std::move(adopted).value() : GraphicsSpan<std::uint32_t>{};
}
}

std::optional<PointCloudData> VtkPolyDataGeometry::pointCloudFrom(vtkPolyData* data)
{
    if (data == nullptr || data->GetNumberOfPoints() <= 0)
    {
        return std::nullopt;
    }

    GraphicsFrameBuilder builder;
    PointCloudData cloud;
    cloud.xyz = copyPoints(builder, data);
    vtkDataArray* colorArray = nullptr;
    appendPointColors(builder, data->GetPointData(), data->GetNumberOfPoints(), cloud.rgb, colorArray);
    appendScalarFields(builder, data->GetPointData(), data->GetNumberOfPoints(), colorArray, nullptr,
                       cloud.scalarFields);
    return cloud.isValid() ? std::optional<PointCloudData>(std::move(cloud)) : std::nullopt;
}

std::optional<SurfaceMeshData> VtkPolyDataGeometry::surfaceMeshFrom(vtkPolyData* data)
{
    if (data == nullptr || data->GetNumberOfPoints() <= 0
        || (data->GetNumberOfPolys() == 0 && data->GetNumberOfStrips() == 0))
    {
        return std::nullopt;
    }

    auto triangulator = vtkSmartPointer<vtkTriangleFilter>::New();
    triangulator->SetInputData(data);
    triangulator->Update();
    vtkPolyData* triangles = triangulator->GetOutput();
    if (!triangles || triangles->GetNumberOfPoints() <= 0 || triangles->GetNumberOfPolys() <= 0)
    {
        return std::nullopt;
    }

    GraphicsFrameBuilder builder;
    SurfaceMeshData mesh;
    mesh.xyz = copyPoints(builder, triangles);
    mesh.triangles = copyTriangles(builder, triangles);
    vtkDataArray* colorArray = nullptr;
    appendPointColors(builder, triangles->GetPointData(), triangles->GetNumberOfPoints(), mesh.rgb, colorArray);
    vtkDataArray* heightArray = appendHeight(
        builder, triangles->GetPointData(), triangles->GetNumberOfPoints(), mesh.scalars);
    appendScalarFields(builder, triangles->GetPointData(), triangles->GetNumberOfPoints(), colorArray,
                       heightArray, mesh.scalarFields);
    return mesh.isValid() ? std::optional<SurfaceMeshData>(std::move(mesh)) : std::nullopt;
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
