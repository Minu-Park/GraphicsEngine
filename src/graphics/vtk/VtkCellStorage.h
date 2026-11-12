#pragma once

/** @file VtkCellStorage.h
 * @brief Builds exact cell arrays with the smallest supported signed index width.
 */

#include <vtkCellArray.h>
#include <vtkSmartPointer.h>
#include <vtkTypeInt32Array.h>
#include <vtkTypeInt64Array.h>

#include <limits>
#include <new>

/** Chooses 32-bit storage only when every point ID and offset can fit. */
[[nodiscard]] inline bool vtkCellIndicesFitInt32(const vtkIdType pointCount,
                                                const vtkIdType connectivityCount) noexcept
{
    constexpr auto maximum = (std::numeric_limits<vtkTypeInt32>::max)();
    return pointCount >= 0 && connectivityCount >= 0
        && pointCount <= maximum && connectivityCount <= maximum;
}

/** The GUI-thread caller fills both final arrays directly, without a staging copy. */
template <typename Fill>
[[nodiscard]] vtkSmartPointer<vtkCellArray> buildVtkCellStorage(
    const vtkIdType pointCount, const vtkIdType cellCount,
    const vtkIdType connectivityCount, Fill&& fill)
{
    auto cells = vtkSmartPointer<vtkCellArray>::New();
    const auto build = [&](auto offsets, auto connectivity) {
        if (!offsets->SetNumberOfValues(cellCount + 1)
            || !connectivity->SetNumberOfValues(connectivityCount))
            throw std::bad_alloc();
        fill(offsets->GetPointer(0), connectivityCount > 0 ? connectivity->GetPointer(0) : nullptr);
        cells->SetData(offsets, connectivity);
    };
    if (vtkCellIndicesFitInt32(pointCount, connectivityCount))
        build(vtkSmartPointer<vtkTypeInt32Array>::New(), vtkSmartPointer<vtkTypeInt32Array>::New());
    else
        build(vtkSmartPointer<vtkTypeInt64Array>::New(), vtkSmartPointer<vtkTypeInt64Array>::New());
    return cells;
}
