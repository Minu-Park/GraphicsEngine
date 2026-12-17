// Same-version baseline: the legacy Viewer built a vtkStaticCellLocator and
// asked it for the first intersection of a bounded ray. Query just the one ray
// of interest here; do not call the new package's projection/layout helper.
#include <graphics/data/GraphicsData.h>

#include <vtkCellArray.h>
#include <vtkGenericCell.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkStaticCellLocator.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <optional>

std::optional<float> legacyXyPositiveRay(const SurfaceMeshData& mesh, double x, double y, double spacing)
{
    vtkNew<vtkPoints> points;
    double low = std::numeric_limits<double>::infinity();
    double high = -low;
    points->SetNumberOfPoints(static_cast<vtkIdType>(mesh.xyz.size() / 3));
    for (std::size_t i = 0; i < mesh.xyz.size(); i += 3) {
        points->SetPoint(static_cast<vtkIdType>(i / 3), mesh.xyz.data() + i);
        low = std::min(low, static_cast<double>(mesh.xyz[i + 2]));
        high = std::max(high, static_cast<double>(mesh.xyz[i + 2]));
    }
    vtkNew<vtkCellArray> cells;
    cells->AllocateExact(static_cast<vtkIdType>(mesh.triangles.size() / 3), static_cast<vtkIdType>(mesh.triangles.size()));
    for (std::size_t i = 0; i < mesh.triangles.size(); i += 3) {
        const vtkIdType indices[]{mesh.triangles[i], mesh.triangles[i + 1], mesh.triangles[i + 2]};
        cells->InsertNextCell(3, indices);
    }
    vtkNew<vtkPolyData> data;
    data->SetPoints(points);
    data->SetPolys(cells);
    vtkNew<vtkStaticCellLocator> locator;
    locator->SetDataSet(data);
    locator->BuildLocator();

    const auto margin = std::max(1.0, (high - low) * .001);
    const double start[]{x, y, high + margin};
    const double end[]{x, y, low - margin};
    double fraction{}, hit[3]{}, parametric[3]{};
    int subId{};
    vtkIdType cellId{};
    vtkNew<vtkGenericCell> cell;
    if (!locator->IntersectWithLine(start, end, spacing * 1.0e-8, fraction, hit, parametric, subId, cellId, cell))
        return std::nullopt;
    return static_cast<float>(hit[2]);
}
