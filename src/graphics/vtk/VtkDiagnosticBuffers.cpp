#include "engine/GraphicsDiagnosticBuffers.h"

#include <vtkCellArray.h>
#include <vtkCellData.h>
#include <vtkDataArray.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>

void GraphicsDiagnosticBuffers::addDataArray(std::vector<Span>& spans, vtkDataArray* array)
{
    if (array != nullptr && array->HasStandardMemoryLayout() && array->GetNumberOfValues() > 0 && array->GetDataTypeSize() > 0)
    {
        const auto values = static_cast<std::size_t>(array->GetNumberOfValues());
        const auto elementBytes = static_cast<std::size_t>(array->GetDataTypeSize());
        if (values > (std::numeric_limits<std::size_t>::max)() / elementBytes) return;
        add(spans, static_cast<const std::uint8_t*>(array->GetVoidPointer(0)),
            values * elementBytes, true);
    }
}

void GraphicsDiagnosticBuffers::addPolyData(std::vector<Span>& spans, vtkPolyData* data)
{
    if (data == nullptr) return;
    if (data->GetPoints() != nullptr) addDataArray(spans, data->GetPoints()->GetData());
    if (data->GetPointData() != nullptr)
    {
        addDataArray(spans, data->GetPointData()->GetScalars());
        for (int i = 0; i < data->GetPointData()->GetNumberOfArrays(); ++i)
            addDataArray(spans, data->GetPointData()->GetArray(i));
    }
    if (data->GetCellData() != nullptr)
    {
        for (int i = 0; i < data->GetCellData()->GetNumberOfArrays(); ++i)
            addDataArray(spans, data->GetCellData()->GetArray(i));
    }
    const auto addCells = [&spans](vtkCellArray* cells)
    {
        if (cells != nullptr && cells->GetNumberOfCells() > 0)
        {
            addDataArray(spans, cells->GetOffsetsArray());
            addDataArray(spans, cells->GetConnectivityArray());
        }
    };
    addCells(data->GetVerts());
    addCells(data->GetLines());
    addCells(data->GetPolys());
    addCells(data->GetStrips());
}
