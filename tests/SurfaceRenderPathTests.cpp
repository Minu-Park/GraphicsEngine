#include "graphics/vtk/pointcloud/PointCloudRenderPath.h"
#include "engine/GraphicsFrameBuilder.h"
#include "graphics/vtk/surface/SurfaceRenderPath.h"
#include "graphics/data/GraphicsFiniteRange.h"
#include "graphics/vtk/VtkScalarColorMapping.h"
#include "graphics/vtk/VtkCellStorage.h"
#include "engine/range/RangeFrameGeometryBuilder.h"

#include <QTest>
#include "engine/GraphicsDiagnosticBuffers.h"
#include <vtkSOADataArrayTemplate.h>
#include "engine/GraphicsImageScalar.h"
#include <vtkDoubleArray.h>

#include <vtkActor.h>
#include <vtkCellArray.h>
#include <vtkCellArrayIterator.h>
#include <vtkFloatArray.h>
#include <vtkLookupTable.h>
#include <vtkMapper.h>
#include <vtkMath.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkSmartPointer.h>
#include <vtkUnsignedCharArray.h>

#include <array>
#include <cstdlib>
#include <new>
#include <cmath>
#include <limits>
#include <vector>
#include <type_traits>

namespace
{
thread_local int allocationFailureCountdown = -1;
thread_local bool allocationFailureInjected = false;
void* testAllocate(std::size_t size)
{
    if (size >= 1024U * 1024U && allocationFailureCountdown > 0
        && --allocationFailureCountdown == 0) {
        allocationFailureInjected = true;
        throw std::bad_alloc();
    }
    if (auto* result = std::malloc(size ? size : 1)) return result;
    throw std::bad_alloc();
}
}
void* operator new(std::size_t size) { return testAllocate(size); }
void* operator new[](std::size_t size) { return testAllocate(size); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

namespace
{
template <typename T>
GraphicsSpan<T> makeSpan(std::vector<T> values)
{
    GraphicsFrameBuilder builder;
    return builder.adopt(std::move(values)).value();
}

RangeFrame makeFrame()
{
    RangeFrame frame;
    frame.width = 2;
    frame.height = 2;
    frame.zValues = makeSpan<float>({1.0F, 2.0F, 3.0F, 4.0F});
    return frame;
}

std::array<double, 2> mapperRange(vtkActor* actor)
{
    std::array<double, 2> range{};
    actor->GetMapper()->GetScalarRange(range.data());
    return range;
}
}

class SurfaceRenderPathTests final : public QObject
{
    Q_OBJECT

private slots:
    void preparedRangeSharesImmutableTopologyAndPreservesFields()
    {
        auto frame = makeFrame();
        frame.intensity = makeSpan<float>({1, 1000, 3, 4});
        frame.intensityValidMask = makeSpan<std::uint8_t>({1, 0, 1, 1});
        frame.confidence = makeSpan<float>({4, 3, 2, 1});
        frame.confidenceValidMask = makeSpan<std::uint8_t>({1, 1, 0, 1});
        auto first = RangeSurfaceGeometry::build(frame);
        QVERIFY(first.has_value());
        QCOMPARE(first->xyz, std::vector<float>({0,0,1, 1,0,2, 0,1,3, 1,1,4}));
        QVERIFY(std::isnan(first->intensity[1])); QVERIFY(std::isnan(first->confidence[2]));
        QCOMPARE(first->intensityRange.maximum, 4.0);
        const auto topology = first->topology;
        const auto oldIds = topology->pointIds;
        frame.zValues = makeSpan<float>({10.0F, 2.0F, 3.0F, 4.0F});
        auto second = RangeSurfaceGeometry::build(frame, topology);
        QVERIFY(second.has_value()); QCOMPARE(second->topology, topology);
        QCOMPARE(first->heights[0], 1.0F); QCOMPARE(second->heights[0], 10.0F);
        frame.zValues = makeSpan<float>({10.0F, std::numeric_limits<float>::quiet_NaN(), 3.0F, 4.0F});
        auto third = RangeSurfaceGeometry::build(frame, topology);
        QVERIFY(third.has_value()); QVERIFY(third->topology != topology);
        QCOMPARE(topology->pointIds, oldIds);
        QCOMPARE(third->topology->validIndices, std::vector<std::size_t>({0,2,3}));
        SurfaceRenderPath path;
        path.setPreparedRange(std::move(*third));
        QCOMPARE(path.rangePointId(1), vtkIdType(-1));
        QCOMPARE(path.rangeSampleIndex(1), std::optional<std::size_t>(2));
        QCOMPARE(path.polyData()->GetNumberOfCells(), vtkIdType(1));
        path.setRangeFrame(RangeFrame{});
        QCOMPARE(path.polyData()->GetNumberOfPoints(), vtkIdType(3));
        double position[3]; path.polyData()->GetPoint(0, position);
        QCOMPARE(position[2], 10.0);
        QCOMPARE(first->topology, topology);
        std::atomic<bool> stop{true};
        QVERIFY(!RangeSurfaceGeometry::build(frame, topology, &stop));
        QCOMPARE(topology->pointIds, oldIds);
    }

    void cellStorageUsesWideIndicesWhenRequired()
    {
        if (sizeof(vtkIdType) < 8) QSKIP("This boundary requires 64-bit VTK point IDs.");
        const auto wide = static_cast<vtkIdType>(vtkTypeInt64{1} << 31);
        auto cells = buildVtkCellStorage(wide + 1, 1, 3, [wide](auto* offsets, auto* connectivity) {
            offsets[0] = 0; offsets[1] = 3;
            connectivity[0] = 0; connectivity[1] = 1;
            using Index = std::remove_reference_t<decltype(connectivity[2])>;
            connectivity[2] = static_cast<Index>(wide);
        });
        QCOMPARE(cells->GetConnectivityArray()->GetDataTypeSize(), 8);
        vtkIdType count = 0; const vtkIdType* points = nullptr;
        cells->GetCellAtId(0, count, points);
        QCOMPARE(count, vtkIdType(3)); QCOMPARE(points[2], wide);
        auto compact = buildVtkCellStorage(4, 1, 3, [](auto* offsets, auto* connectivity) {
            offsets[0] = 0; offsets[1] = 3;
            connectivity[0] = 0; connectivity[1] = 1; connectivity[2] = 3;
        });
        QCOMPARE(compact->GetOffsetsArray()->GetDataTypeSize(), 4);
        QVERIFY(!vtkCellIndicesFitInt32(4, wide));
    }

    void compactMeshAndCloudCellsKeepOriginalPointIds()
    {
        SurfaceMeshData mesh;
        mesh.xyz = makeSpan<float>({0,0,1, 1,0,2, 0,1,3, 1,1,4});
        mesh.triangles = makeSpan<std::uint32_t>({0,1,3, 0,3,2});
        SurfaceRenderPath surface;
        surface.setSurfaceMesh(mesh);
        auto* cells = surface.polyData()->GetPolys();
        QCOMPARE(cells->GetConnectivityArray()->GetDataTypeSize(), 4);
        QCOMPARE(cells->GetOffsetsArray()->GetDataTypeSize(), 4);
        for (vtkIdType cell = 0; cell < 2; ++cell) {
            vtkIdType count = 0; const vtkIdType* points = nullptr;
            cells->GetCellAtId(cell, count, points);
            QCOMPARE(count, vtkIdType(3));
            for (vtkIdType i = 0; i < 3; ++i)
                QCOMPARE(points[i], vtkIdType(mesh.triangles[static_cast<std::size_t>(cell * 3 + i)]));
        }
        PointCloudData cloud; cloud.xyz = mesh.xyz;
        PointCloudRenderPath path; path.setPointCloud(std::move(cloud));
        auto* vertices = path.polyData()->GetVerts();
        QCOMPARE(vertices->GetConnectivityArray()->GetDataTypeSize(), 4);
        QCOMPARE(vertices->GetNumberOfCells(), vtkIdType(1));
        vtkIdType count = 0; const vtkIdType* points = nullptr;
        vertices->GetCellAtId(0, count, points);
        QCOMPARE(count, vtkIdType(4));
        for (vtkIdType i = 0; i < count; ++i) QCOMPARE(points[i], i);
    }

    void diagnosticSpansUnionAliasesAndSeparateCapacity()
    {
        std::vector<std::uint8_t> storage(32);
        storage.reserve(64);
        GraphicsDiagnosticBuffers ledger;
        GraphicsDiagnosticBuffers::add(ledger.spans, storage.data(), 16, false);
        GraphicsDiagnosticBuffers::add(ledger.spans, storage.data() + 8, 16, true);
        GraphicsDiagnosticBuffers::add(ledger.spans, storage.data(), storage.capacity(), true, true);
        const auto totals = ledger.totals();
        QCOMPARE(totals.sourceBytes, std::uint64_t(16));
        QCOMPARE(totals.totalBytes, std::uint64_t(24));
        QCOMPARE(totals.derivedExclusiveBytes, std::uint64_t(8));
        QCOMPARE(totals.reservedVectorCapacityBytes, std::uint64_t(storage.capacity()));
        auto noncontiguous = vtkSmartPointer<vtkSOADataArrayTemplate<float>>::New();
        noncontiguous->SetNumberOfComponents(3);
        noncontiguous->SetNumberOfTuples(4);
        QVERIFY(!noncontiguous->HasStandardMemoryLayout());
        const auto before = ledger.spans.size();
        GraphicsDiagnosticBuffers::addDataArray(ledger.spans, noncontiguous);
        QCOMPARE(ledger.spans.size(), before);
    }

    void diagnosticSurfacePayloadTracksReplacementAndClear()
    {
        auto source = makeFrame();
        SurfaceRenderPath path;
        path.setRangeFrame(source);
        GraphicsDiagnosticBuffers ledger;
        GraphicsDiagnosticBuffers::addRange(ledger.spans, source, false);
        path.appendDiagnosticBuffers(ledger);
        const auto first = ledger.totals();
        QCOMPARE(first.sourceBytes, std::uint64_t(16));
        QVERIFY(first.derivedExclusiveBytes > 0);
        QVERIFY(first.reservedVectorCapacityBytes > 0);
        source.zValues = makeSpan<float>({8.0F, 2.0F, 3.0F, 4.0F});
        path.setRangeFrame(source);
        GraphicsDiagnosticBuffers updated;
        GraphicsDiagnosticBuffers::addRange(updated.spans, source, false);
        path.appendDiagnosticBuffers(updated);
        QCOMPARE(updated.totals().totalBytes, first.totalBytes);
        path.clear();
        GraphicsDiagnosticBuffers cleared;
        path.appendDiagnosticBuffers(cleared);
        QCOMPARE(cleared.totals().totalBytes, std::uint64_t(0));
    }

    void scalarImageSurfacePreservesCodesAndHoles()
    {
        SurfaceRenderPath path;
        const auto check = [&](GraphicsImagePixelFormat format, auto samples) {
            using T = typename decltype(samples)::value_type;
            GraphicsFrameBuilder builder;
            auto owned = std::make_shared<std::vector<T>>(samples);
            GraphicsImage image;
            image.pixels = builder.borrow<std::uint8_t>(
                owned,
                reinterpret_cast<const std::uint8_t*>(owned->data()),
                owned->size() * sizeof(T),
                GraphicsBorrow::Immutable).value();
            image.width = image.height = 2; image.stride = 2 * sizeof(T);
            image.pixelFormat = format;
            const auto original = *owned;
            path.setScalarImage(image);
            QVERIFY(path.isScalarImageSurface());
            QCOMPARE(path.rangeSampleCount(), std::size_t(4));
            QVERIFY(vtkDoubleArray::SafeDownCast(path.polyData()->GetPoints()->GetData()));
            QVERIFY(vtkDoubleArray::SafeDownCast(path.polyData()->GetPointData()->GetScalars()));
            for (std::size_t i = 0; i < samples.size(); ++i) {
                if (std::isfinite(static_cast<double>(samples[i]))) {
                    const auto pointId = path.rangePointId(i); QVERIFY(pointId >= 0);
                    QCOMPARE(path.rangeSampleIndex(pointId).value(), i);
                    double point[3]; path.polyData()->GetPoint(pointId, point);
                    QCOMPARE(point[0], double(i % 2)); QCOMPARE(point[1], double(i / 2));
                    QCOMPARE(point[2], static_cast<double>(samples[i]));
                    QCOMPARE(path.polyData()->GetPointData()->GetScalars()->GetTuple1(pointId), point[2]);
                    QCOMPARE((*owned)[i], original[i]);
                } else { QCOMPARE(path.rangePointId(i), vtkIdType(-1)); }
            }
        };
        SurfaceRenderOptions options; options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        path.setRenderOptions(options);
        check(GraphicsImagePixelFormat::Mono32, std::vector<std::uint32_t>{4294967295U,4294967294U,4294967294U,4294967295U});
        QCOMPARE(mapperRange(path.actor()), (std::array<double,2>{4294967294.0,4294967295.0}));
        check(GraphicsImagePixelFormat::Mono32, std::vector<std::uint32_t>{3U,4U,5U,6U});
        QCOMPARE(mapperRange(path.actor()), (std::array<double,2>{4294967294.0,4294967295.0}));
        options.scalarRangeMode = ScalarRangeMode::FrameAuto; path.setRenderOptions(options);
        check(GraphicsImagePixelFormat::Mono32, std::vector<std::uint32_t>{4294967295U,4294967294U,16777217U,0U});
        check(GraphicsImagePixelFormat::Mono32Signed, std::vector<std::int32_t>{INT32_MIN,INT32_MAX,-16777217,0});
        check(GraphicsImagePixelFormat::Mono16, std::vector<std::uint16_t>{65535,32768,1,0});
        check(GraphicsImagePixelFormat::Mono8, std::vector<std::uint8_t>{255,128,1,0});
        check(GraphicsImagePixelFormat::Mono32Float, std::vector<float>{-2.5F,1.0F,2.0F,std::numeric_limits<float>::quiet_NaN()});
        QCOMPARE(path.polyData()->GetNumberOfPoints(), vtkIdType(3));
        QCOMPARE(path.polyData()->GetNumberOfCells(), vtkIdType(0));
        check(GraphicsImagePixelFormat::Mono32Float, std::vector<float>{-2.5F,std::numeric_limits<float>::infinity(),2.0F,3.5F});
        QCOMPARE(path.polyData()->GetNumberOfCells(), vtkIdType(1));
        check(GraphicsImagePixelFormat::Mono32Float, std::vector<float>(4,std::numeric_limits<float>::quiet_NaN()));
        QVERIFY(!path.hasData()); QCOMPARE(path.polyData()->GetNumberOfCells(), vtkIdType(0));
        path.setRangeFrame(makeFrame());
        QVERIFY(!path.isScalarImageSurface()); QCOMPARE(path.rangeSampleCount(), std::size_t(4));
        path.clear();
        QCOMPARE(path.rangeSampleCount(), std::size_t(0));
    }

    void scalarImageSurfaceUsesPaddedRowsAndRejectsInvalidStorage()
    {
        GraphicsFrameBuilder builder;
        auto data = std::make_shared<std::vector<std::uint8_t>>(std::initializer_list<std::uint8_t>{1,2,99,3,4,99});
        GraphicsImage image;
        image.pixels = builder.borrow<std::uint8_t>(
            data, data->data(), data->size(), GraphicsBorrow::Immutable).value();
        image.width = image.height = 2; image.stride = 3;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        SurfaceRenderPath path; path.setScalarImage(image);
        QCOMPARE(path.polyData()->GetPointData()->GetScalars()->GetTuple1(2), 3.0);
        image.width = 4096; image.height = 2048; image.stride = 4096;
        // Invalid storage must be rejected before reading its allocation.
        QVERIFY(!graphicsImageCanFormSurface(image)); path.setScalarImage(image); QVERIFY(!path.hasData());
    }

    void scalarImageSurfaceAllocationFailureClearsAndRecovers_data()
    {
        QTest::addColumn<int>("allocation");
        QTest::newRow("first-grid-map") << 1;
        QTest::newRow("second-grid-map") << 2;
    }

    void scalarImageSurfaceAllocationFailureClearsAndRecovers()
    {
        QFETCH(int, allocation);
        GraphicsFrameBuilder builder;
        auto bytes = std::make_shared<std::vector<std::uint8_t>>(1024U * 1024U, 17);
        GraphicsImage image;
        image.pixels = builder.borrow<std::uint8_t>(
            bytes, bytes->data(), bytes->size(), GraphicsBorrow::Immutable).value();
        image.width = image.height = 1024; image.stride = 1024;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        SurfaceRenderPath path; path.setRangeFrame(makeFrame());
        QVERIFY(path.hasData());
        QTest::ignoreMessage(QtWarningMsg,
            "SurfaceRenderPath::setScalarImage outcome=not-rendered reason=allocation-failed");
        allocationFailureInjected = false;
        allocationFailureCountdown = allocation;
        bool escaped = false;
        try { path.setScalarImage(image); } catch (const std::bad_alloc&) { escaped = true; }
        allocationFailureCountdown = -1;
        QVERIFY(allocationFailureInjected);
        QVERIFY2(!escaped, "Allocation failure escaped the renderer");
        QVERIFY(!path.hasData()); QVERIFY(!path.isScalarImageSurface());
        QCOMPARE(path.rangeSampleCount(), std::size_t(0));
        QCOMPARE(path.polyData()->GetNumberOfPoints(), vtkIdType(0));
        QCOMPARE(path.polyData()->GetNumberOfCells(), vtkIdType(0));
        QCOMPARE(image.data(), bytes->data()); QCOMPARE(bytes->back(), std::uint8_t(17));
        image.width = image.height = 2; image.stride = 2;
        image.pixels = image.pixels.subspan(0, 4);
        path.setScalarImage(image);
        QVERIFY(path.hasData()); QVERIFY(path.isScalarImageSurface());
        QCOMPARE(path.rangeSampleCount(), std::size_t(4));
        QCOMPARE(path.polyData()->GetNumberOfCells(), vtkIdType(2));
    }

    void scalarImageSurfaceAboveFormerSampleLimit_data()
    {
        QTest::addColumn<GraphicsImagePixelFormat>("format");
        QTest::newRow("uint32") << GraphicsImagePixelFormat::Mono32;
        QTest::newRow("int32") << GraphicsImagePixelFormat::Mono32Signed;
        QTest::newRow("float32") << GraphicsImagePixelFormat::Mono32Float;
    }

    void scalarImageSurfaceAboveFormerSampleLimit()
    {
        QFETCH(GraphicsImagePixelFormat, format);
        constexpr int width = 2049, height = 2048;
        constexpr std::size_t count = std::size_t(width) * height;
        auto data = std::make_shared<std::vector<std::uint32_t>>(count, 0);
        const double expected = format == GraphicsImagePixelFormat::Mono32 ? 4294967295.0
            : format == GraphicsImagePixelFormat::Mono32Signed ? -2147483648.0 : 1.0e30F;
        if (format == GraphicsImagePixelFormat::Mono32) data->back() = UINT32_MAX;
        else if (format == GraphicsImagePixelFormat::Mono32Signed) {
            const std::int32_t value = INT32_MIN;
            std::memcpy(&data->back(), &value, sizeof(value));
        } else {
            const float value = 1.0e30F;
            std::memcpy(&data->back(), &value, sizeof(value));
        }
        GraphicsFrameBuilder builder;
        GraphicsImage image;
        image.pixels = builder.borrow<std::uint8_t>(
            data, reinterpret_cast<const std::uint8_t*>(data->data()), count * 4, GraphicsBorrow::Immutable).value();
        image.width = width; image.height = height; image.stride = width * 4;
        image.pixelFormat = format;
        QVERIFY(graphicsImageCanFormSurface(image));
        SurfaceRenderPath path;
        path.setScalarImage(image);
        QVERIFY(path.isScalarImageSurface());
        QCOMPARE(path.rangeSampleCount(), count);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), vtkIdType(count));
        QCOMPARE(path.polyData()->GetNumberOfCells(), vtkIdType(2) * (width - 1) * (height - 1));
        QCOMPARE(path.rangePointId(count - 1), vtkIdType(count - 1));
        QCOMPARE(path.rangeSampleIndex(vtkIdType(count - 1)).value(), count - 1);
        double point[3]; path.polyData()->GetPoint(vtkIdType(count - 1), point);
        QCOMPARE(point[0], double(width - 1)); QCOMPARE(point[1], double(height - 1));
        QCOMPARE(point[2], expected);
        QCOMPARE(path.polyData()->GetPointData()->GetScalars()->GetTuple1(vtkIdType(count - 1)), expected);
        QCOMPARE(graphicsImageScalarAt(image, width - 1, height - 1), expected);
    }

    void finiteOccupancyChangeRebuildsTopology_data()
    {
        QTest::addColumn<bool>("hasValidMask");
        QTest::newRow("no-mask") << false;
        QTest::newRow("explicit-mask") << true;
    }

    void finiteOccupancyChangeRebuildsTopology()
    {
        QFETCH(bool, hasValidMask);
        SurfaceRenderPath path;
        RangeFrame frame = makeFrame();
        if (hasValidMask)
        {
            frame.validMask = makeSpan<std::uint8_t>(std::vector<std::uint8_t>(frame.zValues.size(), 1U));
        }

        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(4));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(2));

        frame.zValues = makeSpan<float>({1.0F, 2.0F, 3.0F, std::numeric_limits<float>::quiet_NaN()});
        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(3));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(0));

        frame.zValues = makeSpan<float>({1.0F, 2.0F, 3.0F, 4.0F});
        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(4));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(2));
    }

    void largeOrganizedFrameRetainsFullRendererGrid()
    {
        SurfaceRenderPath path;
        RangeFrame frame;
        frame.width = 2001;
        frame.height = 1000;
        frame.zValues = makeSpan<float>(std::vector<float>(
            static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height), 1.0F));

        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(2'001'000));
    }

    void twelveMegapixelStableTopologyReusesOwnedArrays()
    {
        SurfaceRenderPath path;
        RangeFrame frame;
        frame.width = 4000;
        frame.height = 3000;
        std::vector<float> zValues(12'000'000U, 1.0F);
        frame.zValues = makeSpan(zValues);
        path.setRangeFrame(frame);
        auto* data = path.polyData();
        auto* points = data->GetPoints();
        auto* cells = data->GetPolys();
        QCOMPARE(cells->GetOffsetsArray()->GetDataTypeSize(), 4);
        QCOMPARE(cells->GetConnectivityArray()->GetDataTypeSize(), 4);
        auto* pointStorage = points->GetData()->GetVoidPointer(0);
        auto* offsets = cells->GetOffsetsArray()->GetVoidPointer(0);
        auto* connectivity = cells->GetConnectivityArray()->GetVoidPointer(0);
        const auto memoryKiB = data->GetActualMemorySize();
        const vtkIdType cellCount = vtkIdType(3999) * 2999 * 2;
        QCOMPARE(data->GetNumberOfPoints(), vtkIdType(12'000'000));
        QCOMPARE(data->GetNumberOfCells(), cellCount);
        for (int iteration = 0; iteration < 3; ++iteration)
        {
            std::fill(zValues.begin(), zValues.end(), float(iteration + 2));
            frame.zValues = makeSpan(zValues);
            path.setRangeFrame(frame);
            QCOMPARE(path.polyData(), data);
            QCOMPARE(data->GetPoints()->GetData()->GetVoidPointer(0), pointStorage);
            QCOMPARE(data->GetPolys()->GetOffsetsArray()->GetVoidPointer(0), offsets);
            QCOMPARE(data->GetPolys()->GetConnectivityArray()->GetVoidPointer(0), connectivity);
            QCOMPARE(data->GetActualMemorySize(), memoryKiB);
            QCOMPARE(data->GetNumberOfCells(), cellCount);
            double last[3]{};
            data->GetPoint(11'999'999, last);
            QCOMPARE(last[0], 3999.0);
            QCOMPARE(last[1], 2999.0);
            QCOMPARE(last[2], double(iteration + 2));
        }
    }

    void invalidityChangesFullGridTopology()
    {
        SurfaceRenderPath path;
        RangeFrame frame;
        frame.width = 3;
        frame.height = 3;
        std::vector<float> zValues(9U, 1.0F);
        zValues[4] = std::numeric_limits<float>::quiet_NaN();
        frame.zValues = makeSpan(zValues);

        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(8));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(2));

        zValues[4] = 1.0F;
        frame.zValues = makeSpan(std::move(zValues));
        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(8));
    }

    // GE-43: the row-parallel topology build must reproduce the serial
    // row-major point order and cell order exactly, with and without an
    // explicit valid mask. The grid exceeds the parallel threshold.
    void parallelTopologyMatchesSerialReference_data()
    {
        QTest::addColumn<bool>("withValidMask");
        QTest::newRow("finite-occupancy") << false;
        QTest::newRow("valid-mask") << true;
    }

    void parallelTopologyMatchesSerialReference()
    {
        QFETCH(bool, withValidMask);
        RangeFrame frame;
        frame.width = 401;
        frame.height = 301;
        const std::size_t count = static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height);
        std::vector<float> zValues(count);
        std::vector<std::uint8_t> validMask;
        if (withValidMask)
        {
            validMask.assign(count, 1U);
        }
        for (std::size_t index = 0; index < count; ++index)
        {
            zValues[index] = static_cast<float>(index % 97) * 0.5F;
            const bool invalid = (index * 2654435761U) % 17U == 0U;
            if (withValidMask && (index * 40503U) % 29U == 0U)
            {
                // Effective occupancy combines the mask with finite XYZ.
                zValues[index] = std::numeric_limits<float>::quiet_NaN();
            }
            if (invalid)
            {
                if (withValidMask)
                {
                    validMask[index] = 0U;
                }
                else
                {
                    zValues[index] = std::numeric_limits<float>::quiet_NaN();
                }
            }
        }
        frame.zValues = makeSpan(zValues);
        if (withValidMask)
        {
            frame.validMask = makeSpan(std::move(validMask));
        }

        // Serial reference.
        std::vector<vtkIdType> ids(count, -1);
        std::vector<std::array<float, 3>> points;
        for (int y = 0; y < frame.height; ++y)
        {
            for (int x = 0; x < frame.width; ++x)
            {
                const std::size_t index = static_cast<std::size_t>(y) * frame.width + x;
                const bool masked = withValidMask && frame.validMask[index] == 0U;
                if (masked || !std::isfinite(frame.physicalZAt(index)))
                {
                    continue;
                }
                ids[index] = static_cast<vtkIdType>(points.size());
                points.push_back({static_cast<float>(frame.heightMapXAt(index, x)),
                                  static_cast<float>(frame.heightMapYAt(index, y)),
                                  static_cast<float>(frame.physicalZAt(index))});
            }
        }
        std::vector<vtkIdType> cells;
        for (int y = 0; y + 1 < frame.height; ++y)
        {
            for (int x = 0; x + 1 < frame.width; ++x)
            {
                const std::size_t i00 = static_cast<std::size_t>(y) * frame.width + x;
                const std::size_t i01 = i00 + frame.width;
                const vtkIdType p00 = ids[i00], p10 = ids[i00 + 1], p01 = ids[i01], p11 = ids[i01 + 1];
                if (p00 >= 0 && p10 >= 0 && p11 >= 0) cells.insert(cells.end(), {p00, p10, p11});
                if (p00 >= 0 && p11 >= 0 && p01 >= 0) cells.insert(cells.end(), {p00, p11, p01});
            }
        }

        SurfaceRenderPath path;
        path.setRangeFrame(frame);
        vtkPolyData* data = path.polyData();
        QCOMPARE(data->GetNumberOfPoints(), static_cast<vtkIdType>(points.size()));
        QCOMPARE(data->GetPolys()->GetNumberOfCells(), static_cast<vtkIdType>(cells.size() / 3U));
        for (vtkIdType id = 0; id < data->GetNumberOfPoints(); ++id)
        {
            double point[3]{};
            data->GetPoint(id, point);
            const auto& expected = points[static_cast<std::size_t>(id)];
            if (static_cast<float>(point[0]) != expected[0]
                || static_cast<float>(point[1]) != expected[1]
                || static_cast<float>(point[2]) != expected[2])
            {
                QFAIL(qPrintable(QStringLiteral("point %1 differs").arg(id)));
            }
        }
        vtkIdType cellIndex = 0;
        auto iterator = vtk::TakeSmartPointer(data->GetPolys()->NewIterator());
        for (iterator->GoToFirstCell(); !iterator->IsDoneWithTraversal(); iterator->GoToNextCell(), ++cellIndex)
        {
            vtkIdType size = 0;
            const vtkIdType* cell = nullptr;
            iterator->GetCurrentCell(size, cell);
            QCOMPARE(size, vtkIdType(3));
            for (int corner = 0; corner < 3; ++corner)
            {
                if (cell[corner] != cells[static_cast<std::size_t>(cellIndex) * 3U + corner])
                {
                    QFAIL(qPrintable(QStringLiteral("cell %1 differs").arg(cellIndex)));
                }
            }
        }

        // The stable-topology path rewrites coordinates in place with the same order.
        for (float& value : zValues)
        {
            if (std::isfinite(value)) value += 1.0F;
        }
        frame.zValues = makeSpan(std::move(zValues));
        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(points.size()));
        double first[3]{};
        path.polyData()->GetPoint(0, first);
        QCOMPARE(static_cast<float>(first[2]), points.front()[2] + 1.0F);
    }

    // GE-33: a masked auxiliary sample is not a color value and must not
    // widen the automatic range. Confidence follows the same rule.
    void maskedAuxiliarySamplesDoNotWidenColorRange()
    {
        RangeFrame frame;
        frame.width = 3;
        frame.height = 3;
        frame.zValues = makeSpan<float>(std::vector<float>(9U, 1.0F));
        std::vector<float> intensity(9U, 10.0F);
        intensity[4] = 1000.0F;
        frame.intensity = makeSpan(std::move(intensity));
        std::vector<std::uint8_t> intensityMask(9U, 1U);
        intensityMask[4] = 0U;
        frame.intensityValidMask = makeSpan(std::move(intensityMask));
        std::vector<float> confidence(9U, 0.5F);
        confidence[2] = 99.0F;
        frame.confidence = makeSpan(std::move(confidence));
        std::vector<std::uint8_t> confidenceMask(9U, 1U);
        confidenceMask[2] = 0U;
        frame.confidenceValidMask = makeSpan(std::move(confidenceMask));
        QVERIFY(frame.isValid());

        SurfaceRenderPath path;
        SurfaceRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Intensity;
        path.setRenderOptions(options);
        path.setRangeFrame(frame);
        QCOMPARE(mapperRange(path.actor())[0], 10.0);
        QCOMPARE(mapperRange(path.actor())[1], 11.0); // constant field: min + 1

        options.scalarSource = ScalarFieldSource::Confidence;
        path.setRenderOptions(options);
        path.setRangeFrame(frame);
        QCOMPARE(mapperRange(path.actor())[0], 0.5);
        QCOMPARE(mapperRange(path.actor())[1], 1.5);
    }

    // GE-34: clear() starts a new stream, so FirstFrame pins again.
    void derivedPointCloudHonorsAuxiliaryMasks_data()
    {
        QTest::addColumn<bool>("confidence");
        QTest::addColumn<bool>("sparse");
        QTest::newRow("intensity dense") << false << false;
        QTest::newRow("intensity sparse") << false << true;
        QTest::newRow("confidence dense") << true << false;
        QTest::newRow("confidence sparse") << true << true;
    }

    void derivedPointCloudHonorsAuxiliaryMasks()
    {
        QFETCH(bool, confidence);
        QFETCH(bool, sparse);
        RangeFrame frame = makeFrame();
        frame.intensity = makeSpan<float>({10.0F, 20.0F, 9999.0F, 40.0F});
        frame.confidence = makeSpan<float>({100.0F, 200.0F, -9999.0F, 400.0F});
        frame.intensityValidMask = frame.confidenceValidMask = makeSpan<std::uint8_t>({1U, 1U, 0U, 1U});
        if (sparse) frame.validMask = makeSpan<std::uint8_t>({1U, 0U, 1U, 1U});
        const auto pointCount = static_cast<vtkIdType>(sparse ? 3 : 4);
        PointCloudRenderPath path;
        PointCloudRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = confidence ? ScalarFieldSource::Confidence : ScalarFieldSource::Intensity;
        options.scalarRangeMode = ScalarRangeMode::FrameAuto;
        path.setRenderOptions(options);
        GraphicsFrameBuilder cloudBuilder(GraphicsFrameContext::local());
        path.setPointCloud(RangeFrameGeometryBuilder::buildPointCloud(cloudBuilder, frame).value());

        QCOMPARE(path.polyData()->GetNumberOfPoints(), pointCount);
        auto* scalars = path.polyData()->GetPointData()->GetScalars();
        QVERIFY(scalars != nullptr);
        const vtkIdType maskedPoint = sparse ? 1 : 2;
        QVERIFY(std::isnan(scalars->GetComponent(maskedPoint, 0)));
        auto* mapper = vtkPolyDataMapper::SafeDownCast(path.actor()->GetMapper());
        QVERIFY(mapper != nullptr);
        const double* range = mapper->GetScalarRange();
        QCOMPARE(range[0], confidence ? 100.0 : 10.0);
        QCOMPARE(range[1], confidence ? 400.0 : 40.0);
        // The invalid scalar does not remove its valid geometry or mutate source measurements.
        QCOMPARE(frame.intensity[2], 9999.0F);
        QCOMPARE(frame.confidence[2], -9999.0F);
    }

    void pointCloudFirstFrameRangeResetsOnClear()
    {
        PointCloudRenderPath path;
        PointCloudRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Height;
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        path.setRenderOptions(options);

        PointCloudData first;
        first.xyz = makeSpan<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F});
        path.setPointCloud(first);
        QCOMPARE(mapperRange(path.actor())[1], 1.0);

        PointCloudData pinned;
        pinned.xyz = makeSpan<float>({0.0F, 0.0F, 50.0F, 1.0F, 0.0F, 60.0F});
        path.setPointCloud(pinned);
        QCOMPARE(mapperRange(path.actor())[1], 1.0);

        path.clear();
        PointCloudData second;
        second.xyz = makeSpan<float>({0.0F, 0.0F, 100.0F, 1.0F, 0.0F, 200.0F});
        path.setPointCloud(second);
        QCOMPARE(mapperRange(path.actor())[0], 100.0);
        QCOMPARE(mapperRange(path.actor())[1], 200.0);
    }

    // GE-43: Height scalars are derived on demand and always match the latest cloud.
    void pointCloudHeightScalarsFollowLatestCloudOnDemand()
    {
        const auto makeCloud = [](const float zBase)
        {
            PointCloudData cloud;
            cloud.xyz = makeSpan<float>({0.0F, 0.0F, zBase, 1.0F, 0.0F, zBase + 1.0F, 2.0F, 0.0F, zBase + 2.0F});
            cloud.scalarFields.push_back({"Intensity", makeSpan<float>({7.0F, 8.0F, 9.0F}), {}});
            return cloud;
        };
        const auto activeScalar = [](PointCloudRenderPath& path, const vtkIdType index)
        {
            vtkDataArray* scalars = path.polyData()->GetPointData()->GetScalars();
            return scalars != nullptr ? scalars->GetTuple1(index) : -1.0;
        };

        PointCloudRenderPath path;
        PointCloudRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Intensity;
        path.setRenderOptions(options);
        path.setPointCloud(makeCloud(10.0F));
        path.setPointCloud(makeCloud(20.0F));
        QCOMPARE(activeScalar(path, 2), 9.0);

        // Switching to Height must derive the scalars from the current cloud.
        options.scalarSource = ScalarFieldSource::Height;
        path.setRenderOptions(options);
        QCOMPARE(activeScalar(path, 0), 20.0);
        QCOMPARE(activeScalar(path, 2), 22.0);
        QCOMPARE(mapperRange(path.actor())[1], 22.0);

        path.setPointCloud(makeCloud(30.0F));
        QCOMPARE(activeScalar(path, 1), 31.0);
        QCOMPARE(mapperRange(path.actor())[0], 30.0);
    }

    // GE-48: one scalar-range policy serves both 3D render paths.
    void sharedScalarRangePolicyMatchesModes()
    {
        const RainbowRange manual{2.0, 2.0}; // degenerate on purpose
        bool pinned = false;

        auto range = resolveScalarRange(ScalarRangeMode::Fixed, manual, false, 0.0, 0.0, pinned);
        QVERIFY(range.has_value());
        QCOMPARE(range->first, 2.0);
        QCOMPARE(range->second, 3.0); // widened to a non-empty range
        QVERIFY(!pinned);

        QVERIFY(!resolveScalarRange(ScalarRangeMode::FrameAuto, manual, false, 0.0, 1.0, pinned).has_value());
        range = resolveScalarRange(ScalarRangeMode::FrameAuto, manual, true, 5.0, 9.0, pinned);
        QVERIFY(range.has_value() && range->first == 5.0 && range->second == 9.0);
        QVERIFY(!pinned);

        range = resolveScalarRange(ScalarRangeMode::FirstFrame, manual, true, 1.0, 4.0, pinned);
        QVERIFY(range.has_value() && range->first == 1.0 && range->second == 4.0);
        QVERIFY(pinned);
        // A pinned FirstFrame range keeps the table unchanged for later frames.
        QVERIFY(!resolveScalarRange(ScalarRangeMode::FirstFrame, manual, true, 10.0, 20.0, pinned).has_value());
    }

    // GE-48: both 3D paths color through the same Rainbow table and NaN color.
    void renderPathsShareRainbowLookupTable()
    {
        SurfaceRenderPath surface;
        surface.setRangeFrame(makeFrame());
        PointCloudRenderPath cloud;
        PointCloudData points;
        points.xyz = makeSpan<float>({0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F});
        cloud.setPointCloud(points);

        for (vtkActor* actor : {surface.actor(), cloud.actor()})
        {
            auto* table = vtkLookupTable::SafeDownCast(actor->GetMapper()->GetLookupTable());
            QVERIFY(table != nullptr);
            QCOMPARE(table->GetNumberOfTableValues(), vtkIdType{256});
            for (const vtkIdType index : {vtkIdType{0}, vtkIdType{128}, vtkIdType{255}})
            {
                const auto expected = sampleRainbow(static_cast<double>(index) / 255.0);
                double rgba[4]{};
                table->GetTableValue(index, rgba);
                for (int channel = 0; channel < 3; ++channel)
                {
                    // The table keeps 8-bit entries.
                    QCOMPARE(std::lround(rgba[channel] * 255.0), std::lround(expected[channel] * 255.0));
                }
            }
            const double* nanColor = table->GetNanColor();
            QCOMPARE(nanColor[0], kInvalidDataColor[0]);
            QCOMPARE(nanColor[1], kInvalidDataColor[1]);
            QCOMPARE(nanColor[2], kInvalidDataColor[2]);
        }
    }

    // The branch-free scan must ignore NaN and both infinities exactly.
    void finiteRangeScanIgnoresNonFiniteValues()
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        double minValue = 0.0;
        double maxValue = 0.0;
        QVERIFY(scanFiniteRange(std::vector<float>{nan, -inf, 2.5F, inf, -1.25F, nan}, minValue, maxValue));
        QCOMPARE(minValue, -1.25);
        QCOMPARE(maxValue, 2.5);
        QVERIFY(scanFiniteRange(std::vector<float>{-std::numeric_limits<float>::max()}, minValue, maxValue));
        QCOMPARE(minValue, static_cast<double>(-std::numeric_limits<float>::max()));
        minValue = 7.0;
        maxValue = 8.0;
        QVERIFY(!scanFiniteRange(std::vector<float>{nan, inf, -inf}, minValue, maxValue));
        QVERIFY(!scanFiniteRange(std::vector<float>{}, minValue, maxValue));
        QCOMPARE(minValue, 7.0); // untouched when nothing is finite
    }

    void scalarImageColorChangesKeepExactValuesAndReleaseOnMeshTransition()
    {
        GraphicsFrameBuilder builder;
        auto storage = std::make_shared<std::vector<std::uint32_t>>(
            std::initializer_list<std::uint32_t>{4294967294U, 4294967295U, 4294967294U, 4294967295U});
        GraphicsImage image;
        image.pixels = builder.borrow<std::uint8_t>(
            storage,
            reinterpret_cast<const std::uint8_t*>(storage->data()),
            storage->size() * sizeof(std::uint32_t),
            GraphicsBorrow::Immutable).value();
        image.width = 2;
        image.height = 2;
        image.stride = image.width * sizeof(std::uint32_t);
        image.pixelFormat = GraphicsImagePixelFormat::Mono32;
        SurfaceRenderPath path;
        path.setScalarImage(image);
        auto* mapper = vtkPolyDataMapper::SafeDownCast(path.actor()->GetMapper());
        QVERIFY(mapper != nullptr);
        const vtkSmartPointer<vtkDataArray> values = path.polyData()->GetPointData()->GetScalars();
        QVERIFY(values != nullptr);
        SurfaceRenderOptions options = path.renderOptions();
        options.colorMode = ColorMode::Original;
        path.setRenderOptions(options);
        QVERIFY(!mapper->GetScalarVisibility());
        for (const auto source : {ScalarFieldSource::Scalar, ScalarFieldSource::Height})
        {
            options.colorMode = ColorMode::Rainbow;
            options.scalarSource = source;
            path.setRenderOptions(options);
            QVERIFY(mapper->GetScalarVisibility());
            QCOMPARE(path.polyData()->GetPointData()->GetScalars(), values.Get());
            QCOMPARE(values->GetTuple1(0), 4294967294.0);
            QCOMPARE(values->GetTuple1(1), 4294967295.0);
            QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{4294967294.0, 4294967295.0}));
        }

        SurfaceMeshData mesh;
        mesh.xyz = makeSpan<float>({0.0F, 0.0F, 10.0F, 1.0F, 0.0F, 20.0F, 0.0F, 1.0F, 30.0F});
        mesh.triangles = makeSpan<std::uint32_t>({0, 1, 2});
        path.setSurfaceMesh(mesh);
        QVERIFY(!path.isScalarImageSurface());
        QCOMPARE(path.rangeSampleCount(), std::size_t(0));
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{10.0, 30.0}));
        QVERIFY(path.polyData()->GetPointData()->GetScalars() != values.Get());
        path.setRangeFrame(makeFrame());
        QCOMPARE(path.rangeSampleCount(), std::size_t(4));
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{1.0, 4.0}));
    }

    void pointCloudOwnedScalarsUseFiniteRange()
    {
        PointCloudData cloud;
        cloud.xyz = makeSpan<float>({0.0F, 0.0F, 10.0F, 1.0F, 0.0F, 20.0F, 2.0F, 0.0F, 30.0F});
        cloud.scalarFields.push_back({"Scalar", makeSpan<float>({1.0F, std::numeric_limits<float>::infinity(), 3.0F}), {}});
        PointCloudRenderPath path;
        PointCloudRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Scalar;
        path.setRenderOptions(options);
        path.setPointCloud(cloud);
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{1.0, 3.0}));
    }

    // W1.3: the Height range is a finite scan, not vtkDataArray::GetRange().
    void surfaceHeightRangeIgnoresNonFiniteSamples()
    {
        SurfaceRenderPath path;
        RangeFrame frame = makeFrame();
        frame.zValues = makeSpan<float>({1.0F, 2.0F, 3.0F, std::numeric_limits<float>::infinity()});
        path.setRangeFrame(frame);

        // Unrenderable samples are already removed from the topology; the
        // finite scan keeps the applied range on the visible samples only.
        QCOMPARE(path.polyData()->GetNumberOfPoints(), vtkIdType(3));
        QCOMPARE(mapperRange(path.actor())[0], 1.0);
        QCOMPARE(mapperRange(path.actor())[1], 3.0);
    }

    // GE-46: Recenter coordinates switches VTK's vertex-buffer shift/scale.
    // VTK keeps a buffer's last automatic shift/scale after the method is
    // disabled, so each switch must also move owned coordinates to a new array.
    void pointCloudRecenteringSwitchesVertexBufferMode()
    {
        PointCloudRenderPath path;
        PointCloudData cloud;
        cloud.xyz = makeSpan<float>({1.0e6F, 0.0F, 0.0F, 1.0e6F + 1.0F, 0.0F, 1.0F});
        path.setPointCloud(cloud);
        auto* mapper = vtkPolyDataMapper::SafeDownCast(path.actor()->GetMapper());
        QVERIFY(mapper != nullptr);
        const auto method = [mapper]() { return mapper->GetVBOShiftScaleMethod(); };
        const auto coordinates = [&path]()
        {
            return vtkSmartPointer<vtkDataArray>(path.polyData()->GetPoints()->GetData());
        };
        QCOMPARE(method(), static_cast<int>(vtkPolyDataMapper::DISABLE_SHIFT_SCALE));

        PointCloudRenderOptions options = path.renderOptions();
        const vtkSmartPointer<vtkDataArray> original = coordinates();
        options.pointSize = 3.0;
        path.setRenderOptions(options);
        QCOMPARE(coordinates().Get(), original.Get()); // other options keep the buffer

        options.recenterCoordinates = true;
        path.setRenderOptions(options);
        QCOMPARE(method(), static_cast<int>(vtkPolyDataMapper::AUTO_SHIFT_SCALE));
        const vtkSmartPointer<vtkDataArray> recentered = coordinates();
        QVERIFY(recentered.Get() != original.Get());
        double point[3]{};
        path.polyData()->GetPoint(1, point);
        QCOMPARE(point[0], 1.0e6 + 1.0);

        path.setPointCloud(cloud); // the mode holds across live frames
        QCOMPARE(method(), static_cast<int>(vtkPolyDataMapper::AUTO_SHIFT_SCALE));
        QCOMPARE(coordinates().Get(), recentered.Get());

        options.recenterCoordinates = false;
        path.setRenderOptions(options);
        QCOMPARE(method(), static_cast<int>(vtkPolyDataMapper::DISABLE_SHIFT_SCALE));
        QVERIFY(coordinates().Get() != recentered.Get());
    }

    // The mapper copies bounds cached from the upload instead of scanning the
    // input, and every color-source switch keeps the CPU mapping contract.
    void pointCloudCachedBoundsAndModeTransitionsMatchPolyData()
    {
        const auto boundsCopy = [](vtkActor* actor)
        {
            std::array<double, 6> copy{};
            const double* bounds = actor->GetBounds();
            for (std::size_t axis = 0; axis < copy.size(); ++axis)
            {
                copy[axis] = bounds[axis];
            }
            return copy;
        };
        const auto expectBounds = [](vtkActor* actor, const std::array<double, 6>& expected)
        {
            const double* bounds = actor->GetBounds();
            QVERIFY(bounds != nullptr);
            for (std::size_t axis = 0; axis < expected.size(); ++axis)
            {
                QCOMPARE(bounds[axis], expected[axis]);
            }
        };

        PointCloudRenderPath path;
        PointCloudRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Height;
        path.setRenderOptions(options);

        // A finite cloud: the cached bounds equal the poly-data point bounds exactly.
        PointCloudData normal;
        normal.xyz = makeSpan<float>({-2.0F, -1.0F, 0.5F,
                                      3.0F, 4.0F, 8.0F,
                                      1.0F, 2.0F, -3.0F});
        path.setPointCloud(normal);
        expectBounds(path.actor(), {-2.0, 3.0, -1.0, 4.0, -3.0, 8.0});
        {
            const std::array<double, 6> cached = boundsCopy(path.actor());
            const double* dataBounds = path.polyData()->GetBounds();
            for (std::size_t axis = 0; axis < cached.size(); ++axis)
            {
                QCOMPARE(dataBounds[axis], cached[axis]);
            }
        }

        // A translated cloud keeps the same cached-bounds contract.
        PointCloudData shifted;
        shifted.xyz = makeSpan<float>({1.0e6F - 2.0F, -1.0F, 0.5F,
                                       1.0e6F + 3.0F, 4.0F, 8.0F,
                                       1.0e6F + 1.0F, 2.0F, -3.0F});
        path.setPointCloud(shifted);
        expectBounds(path.actor(), {1.0e6 - 2.0, 1.0e6 + 3.0, -1.0, 4.0, -3.0, 8.0});

        // Only the first triplet is fully finite. An invalid sample must neither
        // widen nor poison the fit; vtkPoints::GetBounds() would keep +/-Inf.
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        PointCloudData mixed;
        mixed.xyz = makeSpan<float>({1.0F, 2.0F, 3.0F,
                                     nan, nan, nan,
                                     inf, -inf, 4.0F,
                                     -4.0F, 6.0F, nan,
                                     nan, 5.0F, 9.0F});
        path.setPointCloud(mixed);
        expectBounds(path.actor(), {1.0, 1.0, 2.0, 2.0, 3.0, 3.0});
        for (const double bound : boundsCopy(path.actor()))
        {
            QVERIFY(std::isfinite(bound));
        }

        PointCloudData invalid;
        invalid.xyz = makeSpan<float>({nan, nan, nan, inf, inf, inf, -inf, -inf, -inf});
        path.setPointCloud(invalid);
        QVERIFY(!vtkMath::AreBoundsInitialized(path.actor()->GetBounds()));

        PointCloudData single;
        single.xyz = makeSpan<float>({7.0F, -8.0F, 9.0F});
        path.setPointCloud(single);
        expectBounds(path.actor(), {7.0, 7.0, -8.0, -8.0, 9.0, 9.0});

        path.clear();
        QCOMPARE(path.polyData()->GetNumberOfPoints(), vtkIdType(0));
        QVERIFY(!vtkMath::AreBoundsInitialized(path.actor()->GetBounds()));

        // Color-source switches keep the scalars, range, visibility and bounds.
        PointCloudData cloud;
        cloud.xyz = makeSpan<float>({0.0F, 0.0F, 10.0F,
                                     1.0F, 0.0F, 20.0F,
                                     0.0F, 1.0F, 30.0F});
        cloud.rgb = makeSpan<std::uint8_t>({10, 20, 30, 40, 50, 60, 70, 80, 90});
        cloud.scalarFields.push_back({"Intensity", makeSpan<float>({1.0F, 2.0F, 3.0F}), {}});
        path.setPointCloud(cloud);
        auto* mapper = vtkPolyDataMapper::SafeDownCast(path.actor()->GetMapper());
        QVERIFY(mapper != nullptr);
        const auto scalarComponent = [&path](const vtkIdType index)
        {
            vtkDataArray* scalars = path.polyData()->GetPointData()->GetScalars();
            return scalars != nullptr ? scalars->GetComponent(index, 0) : -1.0;
        };
        const auto expectMappedState = [&]
        {
            QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{10.0, 30.0}));
            vtkDataArray* scalars = path.polyData()->GetPointData()->GetScalars();
            QVERIFY(scalars != nullptr);
            QCOMPARE(QString::fromLatin1(scalars->GetName()), QStringLiteral("Scalar"));
            QVERIFY(mapper->GetScalarVisibility());
        };

        // Height reuses the z range cached with the upload.
        QCOMPARE(scalarComponent(0), 10.0);
        QCOMPARE(scalarComponent(2), 30.0);
        expectMappedState();
        QCOMPARE(boundsCopy(path.actor()), (std::array<double, 6>{0.0, 1.0, 0.0, 1.0, 10.0, 30.0}));

        options.scalarSource = ScalarFieldSource::Intensity;
        path.setRenderOptions(options);
        QCOMPARE(scalarComponent(1), 2.0);
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{1.0, 3.0}));
        QCOMPARE(boundsCopy(path.actor()), (std::array<double, 6>{0.0, 1.0, 0.0, 1.0, 10.0, 30.0}));

        // Original: the RGB array is bound directly and stays visible.
        options.colorMode = ColorMode::Original;
        path.setRenderOptions(options);
        {
            vtkDataArray* rgb = path.polyData()->GetPointData()->GetScalars();
            QVERIFY(rgb != nullptr);
            QCOMPARE(QString::fromLatin1(rgb->GetName()), QStringLiteral("RGB"));
            QCOMPARE(rgb->GetNumberOfComponents(), 3);
        }
        QCOMPARE(scalarComponent(0), 10.0);
        QVERIFY(mapper->GetScalarVisibility());
        QCOMPARE(boundsCopy(path.actor()), (std::array<double, 6>{0.0, 1.0, 0.0, 1.0, 10.0, 30.0}));

        // Explicit Rainbow never falls back: no Confidence field means no color.
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Confidence;
        path.setRenderOptions(options);
        QVERIFY(!mapper->GetScalarVisibility());
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{1.0, 3.0}));
        QCOMPARE(boundsCopy(path.actor()), (std::array<double, 6>{0.0, 1.0, 0.0, 1.0, 10.0, 30.0}));

        // Fixed range: the configured bounds win over the observed z range.
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Height;
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.rainbowRanges.height = RainbowRange{5.0, 9.0};
        path.setRenderOptions(options);
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{5.0, 9.0}));
        auto* table = vtkLookupTable::SafeDownCast(mapper->GetLookupTable());
        QVERIFY(table != nullptr);
        QCOMPARE(table->GetRange()[0], 5.0);
        QCOMPARE(table->GetRange()[1], 9.0);

        // FirstFrame pins the first observed range across later clouds.
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        path.setRenderOptions(options);
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{10.0, 30.0}));
        PointCloudData pinnedCloud;
        pinnedCloud.xyz = makeSpan<float>({0.0F, 0.0F, 50.0F,
                                           1.0F, 0.0F, 60.0F,
                                           0.0F, 1.0F, 70.0F});
        path.setPointCloud(pinnedCloud);
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{10.0, 30.0}));
        // The pinned range does not freeze the cached bounds.
        QCOMPARE(boundsCopy(path.actor()), (std::array<double, 6>{0.0, 1.0, 0.0, 1.0, 50.0, 70.0}));
        // Raw Height keeps the GPU vertex-shader path: no CPU mapped colors.
        QVERIFY(mapper->MapScalars(1.0) == nullptr);
        QVERIFY(mapper->GetColorMapColors() == nullptr);

        // Recentering and sphere points keep the mapped contract and bounds.
        options.scalarRangeMode = ScalarRangeMode::FrameAuto;
        options.recenterCoordinates = true;
        path.setRenderOptions(options);
        QCOMPARE(mapper->GetVBOShiftScaleMethod(), static_cast<int>(vtkPolyDataMapper::AUTO_SHIFT_SCALE));
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{50.0, 70.0}));
        QVERIFY(mapper->GetScalarVisibility());
        QCOMPARE(boundsCopy(path.actor()), (std::array<double, 6>{0.0, 1.0, 0.0, 1.0, 50.0, 70.0}));
        // Recentering switches the same scene to the CPU lookup table.
        QVERIFY(mapper->MapScalars(1.0) != nullptr);
        QVERIFY(mapper->GetColorMapColors() != nullptr);

        options.recenterCoordinates = false;
        options.renderPointsAsSpheres = true;
        path.setRenderOptions(options);
        QVERIFY(path.actor()->GetProperty()->GetRenderPointsAsSpheres());
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{50.0, 70.0}));
        QVERIFY(mapper->GetScalarVisibility());
        QCOMPARE(boundsCopy(path.actor()), (std::array<double, 6>{0.0, 1.0, 0.0, 1.0, 50.0, 70.0}));
        // Sphere points fall back to the CPU lookup table even without recentering.
        QVERIFY(mapper->MapScalars(1.0) != nullptr);
        QVERIFY(mapper->GetColorMapColors() != nullptr);

        options.recenterCoordinates = false;
        options.renderPointsAsSpheres = false;
        path.setRenderOptions(options);
        QCOMPARE(mapper->GetVBOShiftScaleMethod(), static_cast<int>(vtkPolyDataMapper::DISABLE_SHIFT_SCALE));
        // Raw Height returns to the GPU path with no CPU mapped colors.
        QVERIFY(mapper->MapScalars(1.0) == nullptr);
        QVERIFY(mapper->GetColorMapColors() == nullptr);

        // The chunked scan must find extrema at the start, middle and end of a
        // 2,050,000-point cloud (above the 2,000,000-point parallel threshold,
        // with a partial final chunk).
        constexpr std::size_t kPointCount = 2'050'000U;
        std::vector<float> xyz(kPointCount * 3U, 0.0F);
        for (std::size_t point = 0; point < kPointCount; ++point)
        {
            xyz[point * 3U] = static_cast<float>(point % 7U);
            xyz[point * 3U + 1U] = static_cast<float>(point % 5U);
            xyz[point * 3U + 2U] = static_cast<float>(point % 3U);
        }
        xyz[0] = 10.0F;
        xyz[1] = 11.0F;
        xyz[2] = 12.0F;
        xyz[(kPointCount / 2U) * 3U] = -5.0F;
        xyz[(kPointCount / 2U) * 3U + 1U] = -6.0F;
        xyz[(kPointCount / 2U) * 3U + 2U] = -7.0F;
        xyz[(kPointCount - 1U) * 3U] = 3.0F;
        xyz[(kPointCount - 1U) * 3U + 1U] = 4.0F;
        xyz[(kPointCount - 1U) * 3U + 2U] = 5.0F;
        constexpr std::size_t kInvalidPoint = 777U;
        xyz[kInvalidPoint * 3U] = nan;
        xyz[kInvalidPoint * 3U + 1U] = nan;
        xyz[kInvalidPoint * 3U + 2U] = nan;
        PointCloudData bigCloud;
        bigCloud.xyz = makeSpan<float>(std::move(xyz));
        std::vector<float> intensity(kPointCount, 0.0F);
        for (std::size_t point = 0; point < kPointCount; ++point)
        {
            intensity[point] = static_cast<float>(point % 9U);
        }
        intensity[0] = -2.5F;
        intensity[kPointCount / 2U] = 3.5F;
        intensity[kPointCount - 1U] = 9.5F;
        intensity[kInvalidPoint] = nan;
        intensity[kPointCount / 3U] = inf;
        bigCloud.scalarFields.push_back({"Intensity", makeSpan<float>(std::move(intensity)), {}});
        path.setPointCloud(bigCloud);
        expectBounds(path.actor(), {-5.0, 10.0, -6.0, 11.0, -7.0, 12.0});
        vtkDataArray* heightScalars = path.polyData()->GetPointData()->GetScalars();
        QVERIFY(heightScalars != nullptr);
        QCOMPARE(heightScalars->GetNumberOfTuples(), vtkIdType(kPointCount));
        QCOMPARE(heightScalars->GetComponent(0, 0), 12.0);
        QCOMPARE(heightScalars->GetComponent(kPointCount / 2U, 0), -7.0);
        QCOMPARE(heightScalars->GetComponent(kPointCount - 1U, 0), 5.0);
        QVERIFY(std::isnan(heightScalars->GetComponent(kInvalidPoint, 0)));
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{-7.0, 12.0}));
        // The large raw-Height cloud still uses the GPU path, not CPU mapping.
        QVERIFY(mapper->MapScalars(1.0) == nullptr);
        QVERIFY(mapper->GetColorMapColors() == nullptr);

        // The bounded scalar scan ignores NaN/Inf across its static chunks.
        options.scalarSource = ScalarFieldSource::Intensity;
        path.setRenderOptions(options);
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{-2.5, 9.5}));
        // A non-Height scalar source maps on the CPU through the lookup table.
        QVERIFY(mapper->MapScalars(1.0) != nullptr);
        QVERIFY(mapper->GetColorMapColors() != nullptr);

        // A valid but float-unrepresentable Fixed range must stay on the CPU lookup
        // table instead of collapsing the GPU ramp to a single bin.
        options.scalarSource = ScalarFieldSource::Height;
        options.scalarRangeMode = ScalarRangeMode::Fixed;
        options.recenterCoordinates = false;
        options.renderPointsAsSpheres = false;
        options.rainbowRanges.height = RainbowRange{999.99998, 1000.00002};
        path.setRenderOptions(options);
        PointCloudData closeRangeCloud;
        closeRangeCloud.xyz = makeSpan<float>({0.0F, 0.0F, 1000.0F,
                                               1.0F, 0.0F, 1000.0F,
                                               0.0F, 1.0F, 1000.0F});
        path.setPointCloud(closeRangeCloud);
        vtkUnsignedCharArray* fixedColors = mapper->MapScalars(1.0);
        QVERIFY(fixedColors != nullptr);
        QVERIFY(mapper->GetColorMapColors() != nullptr);
        // Z is the range midpoint: bin 128 green, not the collapsed bin 0 blue.
        const unsigned char* rgba = table->MapValue(1000.0);
        QCOMPARE(fixedColors->GetComponent(0, 0), double(rgba[0]));
        QCOMPARE(fixedColors->GetComponent(0, 1), double(rgba[1]));
        QCOMPARE(fixedColors->GetComponent(0, 2), double(rgba[2]));
        QVERIFY(fixedColors->GetComponent(0, 1) > 200.0 && fixedColors->GetComponent(0, 2) < 50.0);

        // A Fixed range narrower than the float rounding error also loses bins on the GPU.
        options.rainbowRanges.height = RainbowRange{1000.0, 1000.001};
        path.setRenderOptions(options);
        PointCloudData narrowCloud;
        narrowCloud.xyz = makeSpan<float>({0.0F, 0.0F, 1000.0005F,
                                           1.0F, 0.0F, 1000.0005F,
                                           0.0F, 1.0F, 1000.0005F});
        path.setPointCloud(narrowCloud);
        QVERIFY(mapper->MapScalars(1.0) != nullptr);
        QVERIFY(mapper->GetColorMapColors() != nullptr);

        // Rounded Fixed endpoints near a bin boundary ([1000.00001, 1001.00001] at
        // Z = 1000.625) must stay on the CPU lookup table (bin 159: R=126) instead of
        // rounding to [1000, 1001] on the GPU (bin 160: R=130).
        options.rainbowRanges.height = RainbowRange{1000.00001, 1001.00001};
        path.setRenderOptions(options);
        PointCloudData boundaryCloud;
        boundaryCloud.xyz = makeSpan<float>({0.0F, 0.0F, 1000.625F,
                                             1.0F, 0.0F, 1000.625F,
                                             0.0F, 1.0F, 1000.625F});
        path.setPointCloud(boundaryCloud);
        vtkUnsignedCharArray* boundaryColors = mapper->MapScalars(1.0);
        QVERIFY(boundaryColors != nullptr);
        QVERIFY(mapper->GetColorMapColors() != nullptr);
        const unsigned char* boundaryRgba = table->MapValue(1000.625);
        QCOMPARE(boundaryColors->GetComponent(0, 0), double(boundaryRgba[0]));
        QCOMPARE(boundaryColors->GetComponent(0, 1), double(boundaryRgba[1]));
        QCOMPARE(boundaryColors->GetComponent(0, 2), double(boundaryRgba[2]));
        QCOMPARE(boundaryColors->GetComponent(0, 0), 126.0);

        // Exact float32 Fixed endpoints on the same cloud keep the GPU path active.
        options.rainbowRanges.height = RainbowRange{1000.0, 1001.0};
        path.setRenderOptions(options);
        QVERIFY(mapper->MapScalars(1.0) == nullptr);
        QVERIFY(mapper->GetColorMapColors() == nullptr);

        // A Fixed range where only the minimum rounds must also stay on the CPU lookup table.
        options.rainbowRanges.height = RainbowRange{1000.00001, 1001.0};
        path.setRenderOptions(options);
        QVERIFY(mapper->MapScalars(1.0) != nullptr);
        QVERIFY(mapper->GetColorMapColors() != nullptr);

        // Exact float span (20.0) with both endpoints shifted in the same direction
        // ([20000001, 20000021] -> [20000000, 20000020]): must stay on the CPU lookup table
        // so Z = 20000002 maps to bin 12 (0, 48, 255), not bin 25 (0, 100, 255).
        options.rainbowRanges.height = RainbowRange{20000001.0, 20000021.0};
        path.setRenderOptions(options);
        PointCloudData shiftedEndpointCloud;
        shiftedEndpointCloud.xyz = makeSpan<float>({0.0F, 0.0F, 20000002.0F,
                                                    100000.0F, 0.0F, 20000002.0F,
                                                    0.0F, 100000.0F, 20000002.0F});
        path.setPointCloud(shiftedEndpointCloud);
        vtkUnsignedCharArray* shiftedColors = mapper->MapScalars(1.0);
        QVERIFY(shiftedColors != nullptr);
        QVERIFY(mapper->GetColorMapColors() != nullptr);
        const unsigned char* shiftedRgba = table->MapValue(20000002.0);
        QCOMPARE(shiftedColors->GetComponent(0, 0), double(shiftedRgba[0]));
        QCOMPARE(shiftedColors->GetComponent(0, 1), double(shiftedRgba[1]));
        QCOMPARE(shiftedColors->GetComponent(0, 2), double(shiftedRgba[2]));
        QCOMPARE(shiftedColors->GetComponent(0, 1), 48.0);

        // A representable Fixed range returns to the GPU vertex-shader path.
        options.rainbowRanges.height = RainbowRange{995.0, 1005.0};
        path.setRenderOptions(options);
        QVERIFY(mapper->MapScalars(1.0) == nullptr);
        QVERIFY(mapper->GetColorMapColors() == nullptr);

        // Pinned FirstFrame at a 2^24-scale offset: float uniforms would shift by
        // multiple bins, so both frames must stay on the CPU lookup table.
        path.clear();
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        path.setRenderOptions(options);
        PointCloudData highOffsetFrame1;
        highOffsetFrame1.xyz = makeSpan<float>({0.0F, 0.0F, 20000000.0F,
                                                100000.0F, 0.0F, 20000000.0F,
                                                0.0F, 100000.0F, 20000000.0F});
        path.setPointCloud(highOffsetFrame1);
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{20000000.0, 20000001.0}));
        vtkUnsignedCharArray* pinnedFrame1Colors = mapper->MapScalars(1.0);
        QVERIFY(pinnedFrame1Colors != nullptr);
        QVERIFY(mapper->GetColorMapColors() != nullptr);
        // Frame 1 sits at the pinned minimum: bin 0 blue.
        QCOMPARE(pinnedFrame1Colors->GetComponent(0, 0), 0.0);
        QCOMPARE(pinnedFrame1Colors->GetComponent(0, 1), 0.0);
        QCOMPARE(pinnedFrame1Colors->GetComponent(0, 2), 255.0);

        PointCloudData highOffsetFrame2;
        highOffsetFrame2.xyz = makeSpan<float>({0.0F, 0.0F, 20000002.0F,
                                                100000.0F, 0.0F, 20000002.0F,
                                                0.0F, 100000.0F, 20000002.0F});
        path.setPointCloud(highOffsetFrame2);
        // FirstFrame keeps the pin across same-size uploads.
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{20000000.0, 20000001.0}));
        vtkUnsignedCharArray* pinnedFrame2Colors = mapper->MapScalars(1.0);
        QVERIFY(pinnedFrame2Colors != nullptr);
        QVERIFY(mapper->GetColorMapColors() != nullptr);
        // Frame 2 clamps above the pinned maximum: bin 255 red, proving the CPU colors
        // were refreshed rather than reusing stale Frame 1 blue.
        QCOMPARE(pinnedFrame2Colors->GetComponent(0, 0), 255.0);
        QCOMPARE(pinnedFrame2Colors->GetComponent(0, 1), 0.0);
        QCOMPARE(pinnedFrame2Colors->GetComponent(0, 2), 0.0);

        // Returning to FrameAuto on a representable cloud reactivates the GPU path.
        options.scalarRangeMode = ScalarRangeMode::FrameAuto;
        path.setRenderOptions(options);
        path.setPointCloud(bigCloud);
        QCOMPARE(mapperRange(path.actor()), (std::array<double, 2>{-7.0, 12.0}));
        QVERIFY(mapper->MapScalars(1.0) == nullptr);
        QVERIFY(mapper->GetColorMapColors() == nullptr);
    }
};

QTEST_APPLESS_MAIN(SurfaceRenderPathTests)

#include "SurfaceRenderPathTests.moc"
