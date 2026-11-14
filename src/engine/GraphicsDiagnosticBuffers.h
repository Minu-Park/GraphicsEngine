#pragma once
#include "engine/GraphicsFrame.h"
#include <vtkCellArray.h>
#include <vtkCellData.h>
#include <vtkDataArray.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <algorithm>
#include <limits>
#include <vector>

/** @brief Renderer-owned CPU span ledger; visits array metadata, never payload samples. */
struct GraphicsDiagnosticBuffers
{
    struct Span
    {
        std::uintptr_t begin = 0U;
        std::uintptr_t end = 0U;
        bool derived = false;
        bool capacity = false;
    };

    struct Totals
    {
        std::uint64_t sourceBytes = 0U;
        std::uint64_t derivedExclusiveBytes = 0U;
        std::uint64_t totalBytes = 0U;
        std::uint64_t reservedVectorCapacityBytes = 0U;
    };

    /** @brief Adds an overflow-checked byte span without reading its storage. */
    template <typename T>
    static void add(std::vector<Span>& spans, const T* data, const std::size_t count,
                    const bool derived, const bool capacity = false)
    {
        if (data == nullptr || count == 0U || count > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
        {
            return;
        }
        const auto begin = reinterpret_cast<std::uintptr_t>(data);
        const auto bytes = static_cast<std::uintptr_t>(count * sizeof(T));
        if (begin <= (std::numeric_limits<std::uintptr_t>::max)() - bytes)
        {
            spans.push_back({begin, begin + bytes, derived, capacity});
        }
    }

    /** @brief Records live elements and reserved vector storage in separate ledgers. */
    template <typename T>
    static void addVector(std::vector<Span>& spans, const std::vector<T>& values, const bool derived)
    {
        add(spans, values.data(), values.size(), derived);
        add(spans, values.data(), values.capacity(), derived, true);
    }

    /** @brief Records a sample buffer span; borrowed samples have no extra capacity. */
    template <typename T>
    static void addVector(std::vector<Span>& spans, const GraphicsSampleBuffer<T>& values, const bool derived)
    {
        add(spans, values.data(), values.size(), derived);
        add(spans, values.data(), values.capacity(), derived, true);
    }

    /** @brief Appends each owned range channel and validity buffer. */
    static void addRange(std::vector<Span>& spans, const RangeFrame& frame, const bool derived)
    {
        addVector(spans, frame.zValues, derived);
        addVector(spans, frame.xValues, derived);
        addVector(spans, frame.yValues, derived);
        addVector(spans, frame.validMask, derived);
        addVector(spans, frame.intensityValidMask, derived);
        addVector(spans, frame.confidenceValidMask, derived);
        addVector(spans, frame.intensity, derived);
        addVector(spans, frame.confidence, derived);
        addVector(spans, frame.rangeRaw, derived);
        addVector(spans, frame.intensityRaw, derived);
        addVector(spans, frame.confidenceRaw, derived);
        addVector(spans, frame.rgb, derived);
    }

    /** @brief Appends point coordinates, colors and scalar field buffers. */
    static void addCloud(std::vector<Span>& spans, const PointCloudData& cloud, const bool derived)
    {
        addVector(spans, cloud.xyz, derived);
        addVector(spans, cloud.rgb, derived);
        for (const ScalarField& field : cloud.scalarFields) addVector(spans, field.values, derived);
    }

    /** @brief Appends mesh coordinates, topology, colors and scalar buffers. */
    static void addSurface(std::vector<Span>& spans, const SurfaceMeshData& surface, const bool derived)
    {
        addVector(spans, surface.xyz, derived);
        addVector(spans, surface.triangles, derived);
        addVector(spans, surface.scalars, derived);
        addVector(spans, surface.rgb, derived);
        for (const ScalarField& field : surface.scalarFields) addVector(spans, field.values, derived);
    }

    /** @brief Appends the native image storage extent. */
    static void addImage(std::vector<Span>& spans, const GraphicsImage& image, const bool derived)
    {
        add(spans, image.storage.get(), image.size, derived);
    }

    /** @brief Records contiguous VTK storage without materializing non-contiguous arrays. */
    static void addDataArray(std::vector<Span>& spans, vtkDataArray* array)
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

    /** @brief Appends existing point, scalar and cell array spans without updating pipelines. */
    static void addPolyData(std::vector<Span>& spans, vtkPolyData* data)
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

    /** @brief Appends all resource payloads in a retained revision. */
    static void addFrame(std::vector<Span>& spans, const GraphicsFrame& frame, const bool derived)
    {
        for (const auto& resource : frame.images) addImage(spans, resource.payload, derived);
        for (const auto& resource : frame.ranges) addRange(spans, resource.payload, derived);
        for (const auto& resource : frame.pointClouds) addCloud(spans, resource.payload, derived);
        for (const auto& resource : frame.surfaces) addSurface(spans, resource.payload, derived);
    }

    /** @brief Counts overlapping address extents once. */
    static std::uint64_t unionBytes(std::vector<Span> spans)
    {
        if (spans.empty()) return 0U;
        std::sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) { return a.begin < b.begin; });
        std::uint64_t bytes = 0U;
        std::uintptr_t begin = spans.front().begin;
        std::uintptr_t end = spans.front().end;
        for (std::size_t i = 1U; i < spans.size(); ++i)
        {
            if (spans[i].begin <= end) end = (std::max)(end, spans[i].end);
            else
            {
                bytes += static_cast<std::uint64_t>(end - begin);
                begin = spans[i].begin;
                end = spans[i].end;
            }
        }
        return bytes + static_cast<std::uint64_t>(end - begin);
    }

    std::vector<Span> spans;
    /** @brief Unions overlapping payload aliases and reports vector capacity separately. */
    Totals totals() const
    {
        std::vector<Span> source;
        std::vector<Span> derived;
        std::vector<Span> reserved;
        for (const Span& span : spans)
        {
            if (span.capacity) reserved.push_back(span);
            else (span.derived ? derived : source).push_back(span);
        }
        const std::uint64_t sourceBytes = unionBytes(source);
        std::vector<Span> all = source;
        all.insert(all.end(), derived.begin(), derived.end());
        const std::uint64_t totalBytes = unionBytes(all);
        return {sourceBytes, totalBytes - sourceBytes, totalBytes, unionBytes(reserved)};
    }
};
