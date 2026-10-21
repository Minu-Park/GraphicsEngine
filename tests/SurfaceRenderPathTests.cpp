#include "graphics/vtk/pointcloud/PointCloudRenderPath.h"
#include "graphics/vtk/surface/SurfaceRenderPath.h"
#include "graphics/data/GraphicsFiniteRange.h"
#include "graphics/vtk/VtkScalarColorMapping.h"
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
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkSmartPointer.h>

#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace
{
RangeFrame makeFrame()
{
    RangeFrame frame;
    frame.width = 2;
    frame.height = 2;
    frame.zValues = {1.0F, 2.0F, 3.0F, 4.0F};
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
        source.zValues[0] = 8;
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
            auto owned = std::make_shared<std::vector<T>>(samples);
            GraphicsImage image;
            image.storage = {owned, reinterpret_cast<const std::uint8_t*>(owned->data())};
            image.width = image.height = 2; image.stride = 2 * sizeof(T);
            image.size = owned->size() * sizeof(T); image.pixelFormat = format;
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
        path.setPolyData(vtkSmartPointer<vtkPolyData>::New());
        QCOMPARE(path.rangeSampleCount(), std::size_t(0));
    }

    void scalarImageSurfaceUsesPaddedRowsAndRejectsUnboundedGeometry()
    {
        auto data = std::make_shared<std::vector<std::uint8_t>>(std::initializer_list<std::uint8_t>{1,2,99,3,4,99});
        GraphicsImage image; image.storage = {data,data->data()};
        image.width = image.height = 2; image.stride = 3; image.size = 6;
        image.pixelFormat = GraphicsImagePixelFormat::Mono8;
        SurfaceRenderPath path; path.setScalarImage(image);
        QCOMPARE(path.polyData()->GetPointData()->GetScalars()->GetTuple1(2), 3.0);
        image.width = 4096; image.height = 2048; image.stride = 4096; image.size = 4096U * 2048U;
        // Eligibility must reject before reading this deliberately undersized test allocation.
        QVERIFY(!graphicsImageCanFormSurface(image)); path.setScalarImage(image); QVERIFY(!path.hasData());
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
            frame.validMask.assign(frame.zValues.size(), 1U);
        }

        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(4));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(2));

        frame.zValues[3] = std::numeric_limits<float>::quiet_NaN();
        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(3));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(0));

        frame.zValues[3] = 4.0F;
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
        frame.zValues.assign(static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height), 1.0F);

        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(2'001'000));
    }

    void twelveMegapixelStableTopologyReusesOwnedArrays()
    {
        SurfaceRenderPath path;
        RangeFrame frame;
        frame.width = 4000;
        frame.height = 3000;
        frame.zValues.assign(12'000'000U, 1.0F);
        path.setRangeFrame(frame);
        auto* data = path.polyData();
        auto* points = data->GetPoints();
        auto* cells = data->GetPolys();
        auto* pointStorage = points->GetData()->GetVoidPointer(0);
        auto* offsets = cells->GetOffsetsArray()->GetVoidPointer(0);
        auto* connectivity = cells->GetConnectivityArray()->GetVoidPointer(0);
        const auto memoryKiB = data->GetActualMemorySize();
        const vtkIdType cellCount = vtkIdType(3999) * 2999 * 2;
        QCOMPARE(data->GetNumberOfPoints(), vtkIdType(12'000'000));
        QCOMPARE(data->GetNumberOfCells(), cellCount);
        for (int iteration = 0; iteration < 3; ++iteration)
        {
            std::fill(frame.zValues.begin(), frame.zValues.end(), float(iteration + 2));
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
        frame.zValues.assign(9U, 1.0F);
        frame.zValues[4] = std::numeric_limits<float>::quiet_NaN();

        path.setRangeFrame(frame);
        QCOMPARE(path.polyData()->GetNumberOfPoints(), static_cast<vtkIdType>(8));
        QCOMPARE(path.polyData()->GetNumberOfCells(), static_cast<vtkIdType>(2));

        frame.zValues[4] = 1.0F;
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
        frame.zValues.resize(count);
        if (withValidMask)
        {
            frame.validMask.assign(count, 1U);
        }
        for (std::size_t index = 0; index < count; ++index)
        {
            frame.zValues[index] = static_cast<float>(index % 97) * 0.5F;
            const bool invalid = (index * 2654435761U) % 17U == 0U;
            if (withValidMask && (index * 40503U) % 29U == 0U)
            {
                // Effective occupancy combines the mask with finite XYZ.
                frame.zValues[index] = std::numeric_limits<float>::quiet_NaN();
            }
            if (invalid)
            {
                if (withValidMask)
                {
                    frame.validMask[index] = 0U;
                }
                else
                {
                    frame.zValues[index] = std::numeric_limits<float>::quiet_NaN();
                }
            }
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
        for (float& value : frame.zValues)
        {
            if (std::isfinite(value)) value += 1.0F;
        }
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
        frame.zValues.assign(9U, 1.0F);
        frame.intensity.assign(9U, 10.0F);
        frame.intensity[4] = 1000.0F;
        frame.intensityValidMask.assign(9U, 1U);
        frame.intensityValidMask[4] = 0U;
        frame.confidence.assign(9U, 0.5F);
        frame.confidence[2] = 99.0F;
        frame.confidenceValidMask.assign(9U, 1U);
        frame.confidenceValidMask[2] = 0U;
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
        frame.intensity = {10.0F, 20.0F, 9999.0F, 40.0F};
        frame.confidence = {100.0F, 200.0F, -9999.0F, 400.0F};
        frame.intensityValidMask = frame.confidenceValidMask = {1U, 1U, 0U, 1U};
        if (sparse) frame.validMask = {1U, 0U, 1U, 1U};
        const auto pointCount = static_cast<vtkIdType>(sparse ? 3 : 4);
        PointCloudRenderPath path;
        PointCloudRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = confidence ? ScalarFieldSource::Confidence : ScalarFieldSource::Intensity;
        options.scalarRangeMode = ScalarRangeMode::FrameAuto;
        path.setRenderOptions(options);
        path.setPointCloud(RangeFrameGeometryBuilder::buildPointCloud(frame));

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
        first.xyz = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F};
        path.setPointCloud(first);
        QCOMPARE(mapperRange(path.actor())[1], 1.0);

        PointCloudData pinned;
        pinned.xyz = {0.0F, 0.0F, 50.0F, 1.0F, 0.0F, 60.0F};
        path.setPointCloud(pinned);
        QCOMPARE(mapperRange(path.actor())[1], 1.0);

        path.clear();
        PointCloudData second;
        second.xyz = {0.0F, 0.0F, 100.0F, 1.0F, 0.0F, 200.0F};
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
            cloud.xyz = {0.0F, 0.0F, zBase, 1.0F, 0.0F, zBase + 1.0F, 2.0F, 0.0F, zBase + 2.0F};
            cloud.scalarFields.push_back({"Intensity", {7.0F, 8.0F, 9.0F}, {}});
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
        points.xyz = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F};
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

    // GE-34: external scalars with infinities must keep a finite LUT range.
    void pointCloudExternalScalarsUseFiniteRange()
    {
        auto points = vtkSmartPointer<vtkPoints>::New();
        auto scalars = vtkSmartPointer<vtkFloatArray>::New();
        scalars->SetName("Scalar");
        const float values[] = {
            1.0F,
            std::numeric_limits<float>::infinity(),
            std::numeric_limits<float>::quiet_NaN(),
            3.0F};
        for (int index = 0; index < 4; ++index)
        {
            points->InsertNextPoint(index, 0.0, 0.0);
            scalars->InsertNextValue(values[index]);
        }
        auto polyData = vtkSmartPointer<vtkPolyData>::New();
        polyData->SetPoints(points);
        polyData->GetPointData()->SetScalars(scalars);

        PointCloudRenderPath path;
        PointCloudRenderOptions options;
        options.colorMode = ColorMode::Rainbow;
        options.scalarSource = ScalarFieldSource::Scalar;
        path.setRenderOptions(options);
        path.setPolyData(polyData);
        QCOMPARE(mapperRange(path.actor())[0], 1.0);
        QCOMPARE(mapperRange(path.actor())[1], 3.0);
    }

    // W1.2: a multi-component array is not one scalar field. Both render paths
    // must fall back to Height instead of one treating it as a scalar.
    void sharedExternalScalarClassificationRequiresOneComponent()
    {
        auto points = vtkSmartPointer<vtkPoints>::New();
        auto pairs = vtkSmartPointer<vtkFloatArray>::New();
        pairs->SetName("Pair");
        pairs->SetNumberOfComponents(2);
        const double zValues[] = {5.0, 6.0, 7.0, 8.0};
        for (int index = 0; index < 4; ++index)
        {
            points->InsertNextPoint(index, 0.0, zValues[index]);
            pairs->InsertNextTuple2(100.0 + index, 1000.0 + index);
        }
        auto polyData = vtkSmartPointer<vtkPolyData>::New();
        polyData->SetPoints(points);
        polyData->GetPointData()->SetScalars(pairs);

        SurfaceRenderOptions surfaceOptions;
        surfaceOptions.colorMode = ColorMode::Automatic;
        surfaceOptions.scalarSource = ScalarFieldSource::Scalar;
        SurfaceRenderPath surface;
        surface.setRenderOptions(surfaceOptions);
        surface.setPolyData(polyData);

        PointCloudRenderOptions cloudOptions;
        cloudOptions.colorMode = ColorMode::Automatic;
        cloudOptions.scalarSource = ScalarFieldSource::Scalar;
        PointCloudRenderPath cloud;
        cloud.setRenderOptions(cloudOptions);
        cloud.setPolyData(polyData);

        QVERIFY(!isExternalScalarArray(pairs));
        QCOMPARE(mapperRange(surface.actor())[0], 5.0);
        QCOMPARE(mapperRange(surface.actor())[1], 8.0);
        QCOMPARE(mapperRange(cloud.actor())[0], 5.0);
        QCOMPARE(mapperRange(cloud.actor())[1], 8.0);
    }

    // W1.3: the Height range is a finite scan, not vtkDataArray::GetRange().
    void surfaceHeightRangeIgnoresNonFiniteSamples()
    {
        SurfaceRenderPath path;
        RangeFrame frame = makeFrame();
        frame.zValues[3] = std::numeric_limits<float>::infinity();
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
        cloud.xyz = {1.0e6F, 0.0F, 0.0F, 1.0e6F + 1.0F, 0.0F, 1.0F};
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

        // External geometry is not rebound; it is re-uploaded once instead.
        auto points = vtkSmartPointer<vtkPoints>::New();
        points->InsertNextPoint(1.0e6, 0.0, 0.0);
        points->InsertNextPoint(1.0e6 + 1.0, 0.0, 1.0);
        auto polyData = vtkSmartPointer<vtkPolyData>::New();
        polyData->SetPoints(points);
        path.setPolyData(polyData);
        const vtkMTimeType uploadedAt = points->GetData()->GetMTime();
        options.recenterCoordinates = true;
        path.setRenderOptions(options);
        QCOMPARE(method(), static_cast<int>(vtkPolyDataMapper::AUTO_SHIFT_SCALE));
        QCOMPARE(path.polyData(), polyData.Get());
        QCOMPARE(path.polyData()->GetPoints()->GetData(), points->GetData());
        QVERIFY(points->GetData()->GetMTime() > uploadedAt);
    }
};

QTEST_APPLESS_MAIN(SurfaceRenderPathTests)

#include "SurfaceRenderPathTests.moc"
