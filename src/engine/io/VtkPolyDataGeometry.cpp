#include "VtkPolyDataGeometry.h"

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
void copyPoints(vtkPolyData* data, GraphicsSampleBuffer<float>& xyz)
{
    const vtkIdType pointCount = data->GetNumberOfPoints();
    xyz.resize(static_cast<std::size_t>(pointCount) * 3U);
    for (vtkIdType point = 0; point < pointCount; ++point)
    {
        double coordinates[3]{};
        data->GetPoint(point, coordinates);
        const std::size_t base = static_cast<std::size_t>(point) * 3U;
        xyz[base] = static_cast<float>(coordinates[0]);
        xyz[base + 1U] = static_cast<float>(coordinates[1]);
        xyz[base + 2U] = static_cast<float>(coordinates[2]);
    }
}

void appendPointColors(
    vtkPointData* pointData,
    const vtkIdType pointCount,
    GraphicsSampleBuffer<std::uint8_t>& colors,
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

        colors.resize(static_cast<std::size_t>(pointCount) * 3U);
        for (vtkIdType point = 0; point < pointCount; ++point)
        {
            const std::size_t base = static_cast<std::size_t>(point) * 3U;
            colors[base] = static_cast<std::uint8_t>(array->GetComponent(point, 0));
            colors[base + 1U] = static_cast<std::uint8_t>(array->GetComponent(point, 1));
            colors[base + 2U] = static_cast<std::uint8_t>(array->GetComponent(point, 2));
        }
        colorArray = array;
        return;
    }
}

void appendScalarFields(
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
        field.values.resize(static_cast<std::size_t>(pointCount));
        for (vtkIdType point = 0; point < pointCount; ++point)
        {
            field.values[static_cast<std::size_t>(point)] =
                static_cast<float>(array->GetComponent(point, 0));
        }
        fields.push_back(std::move(field));
    }
}

vtkDataArray* appendHeight(vtkPointData* pointData,
                           const vtkIdType pointCount,
                           GraphicsSampleBuffer<float>& scalars)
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
    scalars.resize(static_cast<std::size_t>(pointCount));
    for (vtkIdType point = 0; point < pointCount; ++point)
    {
        scalars[static_cast<std::size_t>(point)] = static_cast<float>(
            heightArray->GetComponent(point, 0));
    }
    return heightArray;
}

void copyTriangles(vtkPolyData* data, GraphicsSampleBuffer<std::uint32_t>& triangles)
{
    vtkCellArray* cells = data->GetPolys();
    if (!cells)
    {
        return;
    }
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
}
}

std::optional<PointCloudData> VtkPolyDataGeometry::pointCloudFrom(vtkPolyData* data)
{
    if (data == nullptr || data->GetNumberOfPoints() <= 0)
    {
        return std::nullopt;
    }

    PointCloudData cloud;
    copyPoints(data, cloud.xyz);
    vtkDataArray* colorArray = nullptr;
    appendPointColors(data->GetPointData(), data->GetNumberOfPoints(), cloud.rgb, colorArray);
    appendScalarFields(data->GetPointData(), data->GetNumberOfPoints(), colorArray, nullptr,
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

    SurfaceMeshData mesh;
    copyPoints(triangles, mesh.xyz);
    copyTriangles(triangles, mesh.triangles);
    vtkDataArray* colorArray = nullptr;
    appendPointColors(triangles->GetPointData(), triangles->GetNumberOfPoints(), mesh.rgb, colorArray);
    vtkDataArray* heightArray = appendHeight(
        triangles->GetPointData(), triangles->GetNumberOfPoints(), mesh.scalars);
    appendScalarFields(triangles->GetPointData(), triangles->GetNumberOfPoints(), colorArray,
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
