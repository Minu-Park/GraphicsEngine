#include "engine/GraphicsDiagnosticBuffers.h"
#include "SurfaceRenderPath.h"
#include "engine/GraphicsImageScalar.h"

#include "graphics/vtk/VtkScalarColorMapping.h"
#include "graphics/vtk/VtkHeightScalars.h"
#include "graphics/vtk/VtkCellStorage.h"

#include <vtkObjectFactory.h>
#include <vtkOpenGLActor.h>
#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkFloatArray.h>
#include <vtkDoubleArray.h>
#include <vtkLookupTable.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkUnsignedCharArray.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <new>
#include <stdexcept>
#include <QDebug>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QScopeGuard>
#include <utility>
#include <type_traits>

namespace
{
constexpr std::array<double, 3> kNeutralColor{0.82, 0.82, 0.86};

class SurfaceActor final : public vtkOpenGLActor
{
public:
    static SurfaceActor* New();
    vtkTypeMacro(SurfaceActor, vtkOpenGLActor);

    bool screenReflected = false;

    /**
     * @brief Captures the front-face values read and written during the last render.
     * @details A plain counter can be incremented without touching OpenGL, so a
     *          test built on one cannot tell a real swap from a fabricated count.
     *          Exposed for a native test that also checks the rendered pixels.
     */
    struct WindingEvidence
    {
        std::atomic<int> renders{0};
        std::atomic<int> seenBefore{0};
        std::atomic<int> applied{0};
    };

    static WindingEvidence& windingEvidence() noexcept
    {
        static WindingEvidence evidence;
        return evidence;
    }

    void Render(vtkRenderer* renderer, vtkMapper* mapper) override
    {
        auto* context = QOpenGLContext::currentContext();
        if (!screenReflected)
        {
            Superclass::Render(renderer, mapper);
            return;
        }
        if (context == nullptr)
        {
            // No GL context means nothing is rasterized, so there is no winding to
            // correct. Warn once rather than per render, so a driver or embedding
            // change that starts hitting this path is visible without flooding the
            // log on every frame.
            static const bool warned = [] {
                qWarning("SurfaceActor rendered a reflected mesh with no current OpenGL context; "
                         "front-face winding was left unchanged.");
                return true;
            }();
            Q_UNUSED(warned);
            Superclass::Render(renderer, mapper);
            return;
        }

        // Reflecting the projection reverses window-space winding. Preserve
        // the mesh's original front faces for both shading and backface culling.
        auto* gl = context->functions();
        GLint frontFace = GL_CCW;
        gl->glGetIntegerv(GL_FRONT_FACE, &frontFace);
        const GLint inverted = frontFace == GL_CCW ? GL_CW : GL_CCW;
        gl->glFrontFace(inverted);
        // Record what this frame really asked GL for, so a test can distinguish an
        // executed swap from an armed flag.
        auto& evidence = windingEvidence();
        evidence.seenBefore.store(frontFace, std::memory_order_relaxed);
        evidence.applied.store(inverted, std::memory_order_relaxed);
        evidence.renders.fetch_add(1, std::memory_order_relaxed);
        const auto restore = qScopeGuard([=] { gl->glFrontFace(frontFace); });
        Superclass::Render(renderer, mapper);
    }
};

vtkStandardNewMacro(SurfaceActor);

}

SurfaceRenderPath::SurfaceRenderPath()
    : m_data(vtkSmartPointer<vtkPolyData>::New())
    , m_points(vtkSmartPointer<vtkPoints>::New())
    , m_triangles(vtkSmartPointer<vtkCellArray>::New())
    , m_scalars(vtkSmartPointer<vtkFloatArray>::New())
    , m_mappingScalars(vtkSmartPointer<vtkFloatArray>::New())
    , m_colors(vtkSmartPointer<vtkUnsignedCharArray>::New())
    , m_mapper(vtkSmartPointer<vtkPolyDataMapper>::New())
    , m_actor(vtkSmartPointer<SurfaceActor>::New())
    , m_lookupTable(vtkSmartPointer<vtkLookupTable>::New())
{
    m_points->SetDataTypeToFloat();
    m_scalars->SetName("Height");
    m_mappingScalars->SetName("Scalar");
    m_colors->SetName("RGB");
    m_colors->SetNumberOfComponents(3);

    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars);

    m_lookupTable->SetNumberOfTableValues(256);
    fillRainbowLookupTable(*m_lookupTable);

    m_mapper->SetInputData(m_data);
    m_mapper->ScalarVisibilityOn();
    m_mapper->SetLookupTable(m_lookupTable);
    m_mapper->UseLookupTableScalarRangeOn();
    m_mapper->SetColorModeToMapScalars();

    m_actor->SetMapper(m_mapper);
    applyActorOptions();
}

void SurfaceRenderPath::clear()
{
    resetOwnedData();
    m_data->Initialize();
    resetScalarRangeState();
}

void SurfaceRenderPath::setScreenReflected(const bool enabled)
{
    static_cast<SurfaceActor*>(m_actor.GetPointer())->screenReflected = enabled;
}

bool SurfaceRenderPath::screenReflected() const noexcept
{
    return static_cast<SurfaceActor*>(m_actor.GetPointer())->screenReflected;
}

SurfaceRenderPath::WindingEvidence SurfaceRenderPath::windingEvidence() noexcept
{
    const auto& evidence = SurfaceActor::windingEvidence();
    return {evidence.renders.load(std::memory_order_relaxed),
            evidence.seenBefore.load(std::memory_order_relaxed),
            evidence.applied.load(std::memory_order_relaxed)};
}

void SurfaceRenderPath::setRenderOptions(const SurfaceRenderOptions& options)
{
    if (m_renderOptions == options) return;
    const bool scalarPolicyChanged = m_renderOptions.scalarRangeMode != options.scalarRangeMode
        || m_renderOptions.rainbowRanges != options.rainbowRanges
        || m_renderOptions.colorMode != options.colorMode
        || m_renderOptions.scalarSource != options.scalarSource;

    m_renderOptions = options;
    if (scalarPolicyChanged)
    {
        resetScalarRangeState();
    }

    if (scalarPolicyChanged) fillRainbowLookupTable(*m_lookupTable);
    applyActorOptions();
    if (scalarPolicyChanged) refreshColorMapping();
}

void SurfaceRenderPath::setRangeFrame(const RangeFrame& frame)
{
    // Preserve bound external arrays when a direct caller supplies invalid data.
    if (!frame.canDeriveSurface()) return;
    auto previous = m_rangeGeometry.topology;
    auto prepared = RangeSurfaceGeometry::build(frame, std::move(previous), nullptr,
                                                std::move(m_rangeGeometry));
    if (prepared) setPreparedRange(std::move(*prepared));
}

void SurfaceRenderPath::setPreparedRange(RangeSurfaceGeometry&& geometry)
{
    if (!geometry.topology) return;
    if (m_scalarImageBacked || !m_meshXyz.empty()) resetOwnedData();
    const bool topologyChanged = m_boundRangeTopology != geometry.topology;
    // Keep old external buffers alive until all VTK arrays have been rebound.
    auto previous = std::move(m_rangeGeometry);
    m_rangeGeometry = std::move(geometry);
    const auto& topology = m_rangeGeometry.topology;
    m_cacheWidth = topology->width; m_cacheHeight = topology->height;
    auto* coordinates = vtkFloatArray::SafeDownCast(m_points->GetData());
    coordinates->SetNumberOfComponents(3);
    coordinates->SetArray(m_rangeGeometry.xyz.data(), static_cast<vtkIdType>(m_rangeGeometry.xyz.size()), 1);
    m_scalars->SetArray(m_rangeGeometry.heights.data(), static_cast<vtkIdType>(m_rangeGeometry.heights.size()), 1);
    if (topologyChanged) {
        m_triangles = vtkSmartPointer<vtkCellArray>::New();
        std::visit([&](auto& cells) {
            using Index = typename std::decay_t<decltype(cells.connectivity)>::value_type;
            using Array = std::conditional_t<std::is_same_v<Index, vtkTypeInt32>, vtkTypeInt32Array, vtkTypeInt64Array>;
            auto offsets = vtkSmartPointer<Array>::New();
            auto connectivity = vtkSmartPointer<Array>::New();
            offsets->SetArray(cells.offsets.data(), static_cast<vtkIdType>(cells.offsets.size()), 1);
            connectivity->SetArray(cells.connectivity.data(), static_cast<vtkIdType>(cells.connectivity.size()), 1);
            m_triangles->SetData(offsets, connectivity);
        }, topology->cells);
    }
    m_boundRangeTopology = topology;
    m_points->Modified(); m_scalars->Modified();
    m_data->SetPoints(m_points); m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars); m_data->Modified();
    applyRangeColorMapping();
}

void SurfaceRenderPath::setSurfaceMesh(const SurfaceMeshData& mesh)
{
    if (!mesh.isValid())
    {
        clear();
        return;
    }

    setSurfaceMeshBuffers(mesh.xyz,
                          mesh.triangles,
                          mesh.scalars,
                          mesh.rgb,
                          mesh.scalarFields);
}

void SurfaceRenderPath::setSurfaceMesh(SurfaceMeshData&& mesh)
{
    if (!mesh.isValid())
    {
        clear();
        return;
    }

    setSurfaceMeshBuffers(std::move(mesh.xyz),
                          std::move(mesh.triangles),
                          std::move(mesh.scalars),
                          std::move(mesh.rgb),
                          std::move(mesh.scalarFields));
}

void SurfaceRenderPath::setScalarImage(const GraphicsImage& image)
try
{
    const bool pinned = m_scalarImageBacked && m_hasPinnedScalarRange;
    clear();
    // Release the previous grid's retained capacities before allocating its replacement.
    std::vector<vtkIdType>().swap(m_pointIds);
    std::vector<std::size_t>().swap(m_validIndices);
    if (!graphicsImageCanFormSurface(image)) return;
    m_hasPinnedScalarRange = pinned;

    const auto count = static_cast<std::size_t>(image.width) * image.height;
    std::vector<vtkIdType> pointIds(count, -1);
    std::vector<std::size_t> sampleIndices;
    sampleIndices.reserve(count);
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            const auto sample = static_cast<std::size_t>(y) * image.width + x;
            if (std::isfinite(graphicsImageScalarAt(image, x, y))) {
                pointIds[sample] = static_cast<vtkIdType>(sampleIndices.size());
                sampleIndices.push_back(sample);
            }
        }
    }
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetDataTypeToDouble();
    if (!points->GetData()->SetNumberOfValues(static_cast<vtkIdType>(sampleIndices.size()) * 3))
        throw std::bad_alloc();
    auto values = vtkSmartPointer<vtkDoubleArray>::New();
    values->SetName("Value");
    if (!values->SetNumberOfValues(static_cast<vtkIdType>(sampleIndices.size())))
        throw std::bad_alloc();
    for (std::size_t i = 0; i < sampleIndices.size(); ++i) {
        const int x = static_cast<int>(sampleIndices[i] % image.width);
        const int y = static_cast<int>(sampleIndices[i] / image.width);
        const double value = graphicsImageScalarAt(image, x, y);
        points->SetPoint(static_cast<vtkIdType>(i), x, y, value);
        values->SetValue(static_cast<vtkIdType>(i), value);
    }
    // Allocate exact connectivity once; triangles never cross a missing sample.
    const auto visitTriangles = [&](auto&& emitTriangle) {
        for (int y = 0; y < image.height - 1; ++y) {
            for (int x = 0; x < image.width - 1; ++x) {
                const auto sample = static_cast<std::size_t>(y) * image.width + x;
                const vtkIdType a = pointIds[sample], b = pointIds[sample + 1];
                const vtkIdType c = pointIds[sample + image.width + 1], d = pointIds[sample + image.width];
                if (a >= 0 && b >= 0 && c >= 0) emitTriangle(a, b, c);
                if (a >= 0 && c >= 0 && d >= 0) emitTriangle(a, c, d);
            }
        }
    };
    vtkIdType triangleCount = 0;
    visitTriangles([&](vtkIdType, vtkIdType, vtkIdType) { ++triangleCount; });
    auto cells = buildVtkCellStorage(static_cast<vtkIdType>(sampleIndices.size()),
        triangleCount, triangleCount * 3, [&](auto* offsets, auto* connectivity)
    {
        vtkIdType triangle = 0;
        visitTriangles([&](vtkIdType a, vtkIdType b, vtkIdType c) {
            offsets[triangle] = triangle * 3;
            connectivity[triangle * 3] = a;
            connectivity[triangle * 3 + 1] = b;
            connectivity[triangle * 3 + 2] = c;
            ++triangle;
        });
        offsets[triangleCount] = triangleCount * 3;
    });
    auto data = vtkSmartPointer<vtkPolyData>::New();
    data->SetPoints(points);
    data->SetPolys(cells);
    data->GetPointData()->SetScalars(values);
    installScalarImageData(data);
    m_pointIds = std::move(pointIds);
    m_validIndices = std::move(sampleIndices);
    m_cacheWidth = image.width;
    m_cacheHeight = image.height;
}


catch (const std::bad_alloc&)
{
    discardFailedScalarImage();
    qWarning("SurfaceRenderPath::setScalarImage outcome=not-rendered reason=allocation-failed");
}
catch (const std::length_error&)
{
    discardFailedScalarImage();
    qWarning("SurfaceRenderPath::setScalarImage outcome=not-rendered reason=geometry-size-overflow");
}

void SurfaceRenderPath::discardFailedScalarImage()
{
    // clear() creates new VTK arrays; recovery must only release existing storage.
    if (auto* bound = m_mapper->GetInput()) bound->Initialize();
    m_data->Initialize();
    m_scalarImageValues = nullptr;
    m_scalarImageBacked = false;
    std::vector<vtkIdType>().swap(m_pointIds);
    std::vector<std::size_t>().swap(m_validIndices);
    invalidateCache();
    clearRangeBuffers();
    clearMeshBuffers();
    resetScalarRangeState();
}

void SurfaceRenderPath::installScalarImageData(vtkSmartPointer<vtkPolyData> polyData)
{
    if (polyData == nullptr)
    {
        clear();
        return;
    }

    invalidateCache();
    m_scalarImageBacked = true;
    m_data = std::move(polyData);
    m_scalarImageValues = m_data->GetPointData() != nullptr
        ? m_data->GetPointData()->GetScalars()
        : nullptr;
    m_mapper->SetInputData(m_data);
    applyActorOptions();
    applyScalarImageColorMapping();
}

bool SurfaceRenderPath::hasData() const noexcept
{
    return m_data != nullptr && m_data->GetNumberOfPoints() > 0;
}

vtkActor* SurfaceRenderPath::actor() const noexcept
{
    return m_actor;
}

vtkPolyData* SurfaceRenderPath::polyData() const noexcept
{
    return m_data;
}

const SurfaceRenderOptions& SurfaceRenderPath::renderOptions() const noexcept
{
    return m_renderOptions;
}

std::size_t SurfaceRenderPath::rangeSampleCount() const noexcept
{
    // Unorganized geometry clears these maps; scalar images retain a pixel grid.
    return m_rangeGeometry.topology ? m_rangeGeometry.topology->pointIds.size() : m_pointIds.size();
}

std::optional<std::size_t> SurfaceRenderPath::rangeSampleIndex(const vtkIdType pointId) const noexcept
{
    const auto& indices = m_rangeGeometry.topology ? m_rangeGeometry.topology->validIndices : m_validIndices;
    if (rangeSampleCount() == 0U || pointId < 0
        || static_cast<std::size_t>(pointId) >= indices.size())
    {
        return std::nullopt;
    }
    return indices[static_cast<std::size_t>(pointId)];
}

std::array<int, 2> SurfaceRenderPath::rangeGridSize() const noexcept
{
    return rangeSampleCount() > 0U ? std::array<int, 2>{m_cacheWidth, m_cacheHeight}
                                  : std::array<int, 2>{0, 0};
}

vtkIdType SurfaceRenderPath::rangePointId(const std::size_t sampleIndex) const noexcept
{
    const auto& ids = m_rangeGeometry.topology ? m_rangeGeometry.topology->pointIds : m_pointIds;
    return sampleIndex < ids.size() ? ids[sampleIndex] : -1;
}

void SurfaceRenderPath::resetScalarRangeState()
{
    m_hasPinnedScalarRange = false;
}

void SurfaceRenderPath::applyActorOptions()
{
    auto* property = m_actor->GetProperty();
    if (property == nullptr)
    {
        return;
    }

    property->SetOpacity(clampUnit(m_renderOptions.opacity));
    property->SetColor(clampUnit(kNeutralColor[0]),
                       clampUnit(kNeutralColor[1]),
                       clampUnit(kNeutralColor[2]));
    property->SetEdgeColor(clampUnit(m_renderOptions.edgeColor[0]),
                           clampUnit(m_renderOptions.edgeColor[1]),
                           clampUnit(m_renderOptions.edgeColor[2]));
    property->SetEdgeVisibility(m_renderOptions.showEdges && !m_renderOptions.wireframe);
    property->SetBackfaceCulling(m_renderOptions.backfaceCulling);
    if (m_renderOptions.wireframe)
    {
        property->SetRepresentationToWireframe();
    }
    else
    {
        property->SetRepresentationToSurface();
    }

    switch (m_renderOptions.shadingMode)
    {
    case SurfaceShadingMode::Flat:
        property->SetInterpolationToFlat();
        break;

    case SurfaceShadingMode::Gouraud:
        property->SetInterpolationToGouraud();
        break;

    case SurfaceShadingMode::Phong:
        property->SetInterpolationToPhong();
        break;
    }
}

void SurfaceRenderPath::refreshColorMapping()
{
    if (!hasData())
    {
        return;
    }

    if (m_scalarImageBacked)
    {
        applyScalarImageColorMapping();
        return;
    }

    if (!m_meshXyz.empty())
    {
        applyMeshColorMapping(m_meshXyz.size() / 3U);
        return;
    }

    applyRangeColorMapping();
}

void SurfaceRenderPath::bindMappedScalars(const char* name,
                                         const std::vector<float>& values,
                                         const RainbowRangeKey rangeKey)
{
    m_mappingScalars->SetName(name);
    m_mappingScalars->SetNumberOfComponents(1);
    m_mappingScalars->SetArray(const_cast<float*>(values.data()),
                               static_cast<vtkIdType>(values.size()), 1);
    m_data->GetPointData()->SetScalars(m_mappingScalars);
    double range[2]{0.0, 1.0};
    bool hasValues;
    if (m_rangeGeometry.topology) {
        const auto& observed = &values == &m_rangeGeometry.intensity
            ? m_rangeGeometry.intensityRange : m_rangeGeometry.confidenceRange;
        hasValues = observed.valid; range[0] = observed.minimum; range[1] = observed.maximum;
    } else hasValues = scanFiniteRange(values, range[0], range[1]);
    applyMappedScalarRange(*m_mapper, *m_lookupTable, m_renderOptions, hasValues,
                           range[0], range[1], rangeKey, m_hasPinnedScalarRange);
}

void SurfaceRenderPath::bindMappedScalars(const char* name,
                                         const GraphicsSampleBuffer<float>& values,
                                         const RainbowRangeKey rangeKey)
{
    m_mappingScalars->SetName(name);
    m_mappingScalars->SetNumberOfComponents(1);
    m_mappingScalars->SetArray(const_cast<float*>(values.data()),
                               static_cast<vtkIdType>(values.size()), 1);
    m_data->GetPointData()->SetScalars(m_mappingScalars);
    double range[2]{0.0, 1.0};
    const bool hasValues = scanFiniteRange(values.data(), values.size(), range[0], range[1]);
    applyMappedScalarRange(*m_mapper, *m_lookupTable, m_renderOptions, hasValues,
                           range[0], range[1], rangeKey, m_hasPinnedScalarRange);
}

void SurfaceRenderPath::applyScalarImageColorMapping()
{
    // Scalar images retain their exact double-precision array; deriving Height
    // from float mesh buffers would lose Mono32 integer precision.
    vtkDataArray* values = m_scalarImageValues;
    const bool hasValues = values != nullptr && values->GetNumberOfComponents() == 1;
    const ResolvedColorSource resolved = resolveColorSource(m_renderOptions, false, hasValues, hasValues);
    if (resolved == ResolvedColorSource::Scalar || resolved == ResolvedColorSource::Height)
    {
        m_data->GetPointData()->SetScalars(values);
        double range[2]{0.0, 1.0};
        const bool hasFiniteValues = scanFiniteRange(values, range[0], range[1]);
        applyMappedScalarRange(*m_mapper, *m_lookupTable, m_renderOptions, hasFiniteValues,
                               range[0], range[1], resolved == ResolvedColorSource::Height
                                   ? RainbowRangeKey::Height : RainbowRangeKey::Scalar,
                               m_hasPinnedScalarRange);
        return;
    }
    applyUnavailableColor(*m_mapper, *m_actor);
}

void SurfaceRenderPath::applyRangeColorMapping()
{
    const std::size_t pointCount = m_scalars != nullptr
        ? static_cast<std::size_t>(m_scalars->GetNumberOfTuples())
        : 0U;
    const bool hasRgb = m_rangeGeometry.rgb.size() == pointCount * 3U;
    const std::vector<float>* scalarValues = selectedRangeScalarValues();
    const bool hasHeight = pointCount > 0;
    const bool hasScalar = scalarValues != nullptr && scalarValues->size() == pointCount;
    const ResolvedColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
    if (resolved == ResolvedColorSource::Rgb && hasRgb)
    {
        m_colors->SetName("RGB");
        m_colors->SetNumberOfComponents(3);
        m_colors->SetArray(m_rangeGeometry.rgb.data(), static_cast<vtkIdType>(m_rangeGeometry.rgb.size()), 1);
        m_data->GetPointData()->SetScalars(m_colors);
        applyDirectRgb(*m_mapper);
        return;
    }

    const bool useExplicitScalar = resolved == ResolvedColorSource::Scalar
        && scalarValues != nullptr
        && scalarValues->size() == pointCount;
    if (resolved == ResolvedColorSource::Scalar || resolved == ResolvedColorSource::Height)
    {
        if (resolved == ResolvedColorSource::Scalar && !useExplicitScalar)
        {
            applyUnavailableColor(*m_mapper, *m_actor);
            return;
        }

        if (useExplicitScalar)
        {
            bindMappedScalars("Scalar", *scalarValues, rainbowRangeKeyFor(m_renderOptions.scalarSource));
            return;
        }

        if (resolved == ResolvedColorSource::Height
            && m_scalars != nullptr
            && m_scalars->GetNumberOfTuples() == static_cast<vtkIdType>(pointCount))
        {
            m_data->GetPointData()->SetScalars(m_scalars);
            double range[2]{0.0, 1.0};
            const auto& observed = m_rangeGeometry.heightRange;
            const bool hasValues = observed.valid;
            range[0] = observed.minimum; range[1] = observed.maximum;
            applyMappedScalarRange(*m_mapper, *m_lookupTable, m_renderOptions, hasValues,
                                   range[0], range[1], RainbowRangeKey::Height,
                                   m_hasPinnedScalarRange);
            return;
        }
    }

    applyUnavailableColor(*m_mapper, *m_actor);
}

void SurfaceRenderPath::applyMeshColorMapping(const std::size_t pointCount)
{
    ensureMeshHeightScalars(pointCount);

    const bool hasRgb = m_meshRgb.size() == pointCount * 3U;
    const GraphicsSampleBuffer<float>* scalarValues = selectedMeshScalarValues();
    const bool hasScalar = scalarValues != nullptr && scalarValues->size() == pointCount;
    const bool hasHeight = m_meshHeightScalars.size() == pointCount;
    const ResolvedColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
    if (resolved == ResolvedColorSource::Rgb && hasRgb)
    {
        m_colors->SetName("RGB");
        m_colors->SetNumberOfComponents(3);
        m_colors->SetArray(const_cast<std::uint8_t*>(std::as_const(m_meshRgb).data()), static_cast<vtkIdType>(m_meshRgb.size()), 1);
        m_data->GetPointData()->SetScalars(m_colors);
        applyDirectRgb(*m_mapper);
        return;
    }

    if (resolved == ResolvedColorSource::Scalar && hasScalar)
    {
        bindMappedScalars("Scalar", *scalarValues, rainbowRangeKeyFor(m_renderOptions.scalarSource));
        return;
    }

    if (resolved == ResolvedColorSource::Height && hasHeight)
    {
        bindMappedScalars("Height", m_meshHeightScalars, RainbowRangeKey::Height);
        return;
    }

    applyUnavailableColor(*m_mapper, *m_actor);
}

const std::vector<float>* SurfaceRenderPath::selectedRangeScalarValues() const noexcept
{
    const std::size_t pointCount = m_rangeGeometry.heights.size();
    const auto matches = [pointCount](const std::vector<float>& values) noexcept
    {
        return !values.empty() && values.size() == pointCount;
    };

    switch (m_renderOptions.scalarSource)
    {
    case ScalarFieldSource::Intensity:
        return matches(m_rangeGeometry.intensity) ? &m_rangeGeometry.intensity : nullptr;
    case ScalarFieldSource::Confidence:
        return matches(m_rangeGeometry.confidence) ? &m_rangeGeometry.confidence : nullptr;
    case ScalarFieldSource::Height:
    case ScalarFieldSource::Scalar:
        return nullptr;
    }

    return nullptr;
}

const GraphicsSampleBuffer<float>* SurfaceRenderPath::selectedMeshScalarValues() const noexcept
{
    const std::size_t pointCount = m_meshXyz.size() / 3U;
    const auto matches = [pointCount](const GraphicsSampleBuffer<float>& values) noexcept
    {
        return !values.empty() && values.size() == pointCount;
    };

    if (m_renderOptions.scalarSource == ScalarFieldSource::Intensity)
    {
        for (const ScalarField& field : m_meshScalarFields)
        {
            if (field.name == "Intensity" && matches(field.values))
            {
                return std::addressof(field.values);
            }
        }
        return nullptr;
    }
    if (m_renderOptions.scalarSource == ScalarFieldSource::Confidence)
    {
        for (const ScalarField& field : m_meshScalarFields)
        {
            if (field.name == "Confidence" && matches(field.values))
            {
                return std::addressof(field.values);
            }
        }
        return nullptr;
    }
    if (m_renderOptions.scalarSource == ScalarFieldSource::Scalar && matches(m_meshScalars))
    {
        return std::addressof(m_meshScalars);
    }

    if (m_renderOptions.scalarSource == ScalarFieldSource::Scalar && !m_meshScalarFields.empty())
    {
        for (const ScalarField& field : m_meshScalarFields)
        {
            if (matches(field.values))
            {
                return std::addressof(field.values);
            }
        }
    }

    return nullptr;
}

void SurfaceRenderPath::ensureMeshHeightScalars(const std::size_t pointCount)
{
    if (m_meshHeightScalars.size() == pointCount)
    {
        return;
    }

    fillHeightFromXyz(m_meshXyz, m_meshHeightScalars);
}

void SurfaceRenderPath::resetOwnedData()
{
    m_data = vtkSmartPointer<vtkPolyData>::New();
    m_points = vtkSmartPointer<vtkPoints>::New();
    m_triangles = vtkSmartPointer<vtkCellArray>::New();
    m_scalars = vtkSmartPointer<vtkFloatArray>::New();
    m_mappingScalars = vtkSmartPointer<vtkFloatArray>::New();
    m_colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
    m_scalarImageValues = nullptr;
    m_points->SetDataTypeToFloat();
    m_scalars->SetName("Height");
    m_mappingScalars->SetName("Scalar");
    m_colors->SetName("RGB");
    m_colors->SetNumberOfComponents(3);
    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_data->GetPointData()->SetScalars(m_scalars);
    m_mapper->SetInputData(m_data);
    applyActorOptions();
    invalidateCache();
    clearRangeBuffers();
    clearMeshBuffers();
    m_scalarImageBacked = false;
}

void SurfaceRenderPath::invalidateCache()
{
    m_pointIds.clear();
    m_validIndices.clear();
    m_cacheWidth = 0;
    m_cacheHeight = 0;
}

void SurfaceRenderPath::clearMeshBuffers()
{
    m_meshXyz.clear();
    m_meshScalars.clear();
    m_meshHeightScalars.clear();
    m_meshRgb.clear();
    m_meshScalarFields.clear();
}

void SurfaceRenderPath::clearRangeBuffers()
{
    m_rangeGeometry = {};
    m_boundRangeTopology.reset();
}

void SurfaceRenderPath::setSurfaceMeshBuffers(GraphicsSampleBuffer<float> xyz,
                                              GraphicsSampleBuffer<std::uint32_t> triangles,
                                              GraphicsSampleBuffer<float> scalars,
                                              GraphicsSampleBuffer<std::uint8_t> rgb,
                                              std::vector<ScalarField> scalarFields)
{
    resetOwnedData();

    m_meshXyz = std::move(xyz);
    m_meshScalars = std::move(scalars);
    m_meshRgb = std::move(rgb);
    m_meshScalarFields = std::move(scalarFields);

    const std::size_t pointCount = m_meshXyz.size() / 3U;
    const std::size_t triangleCount = triangles.size() / 3U;

    auto coordinates = vtkSmartPointer<vtkFloatArray>::New();
    coordinates->SetName("XYZ");
    coordinates->SetNumberOfComponents(3);
    coordinates->SetArray(const_cast<float*>(std::as_const(m_meshXyz).data()), static_cast<vtkIdType>(m_meshXyz.size()), 1);

    m_points = vtkSmartPointer<vtkPoints>::New();
    m_points->SetData(coordinates);

    m_triangles = buildVtkCellStorage(static_cast<vtkIdType>(pointCount),
        static_cast<vtkIdType>(triangleCount), static_cast<vtkIdType>(triangles.size()),
        [&](auto* offsets, auto* connectivity)
    {
        for (std::size_t triangle = 0; triangle < triangleCount; ++triangle) {
            offsets[triangle] = triangle * 3U;
            for (std::size_t component = 0; component < 3U; ++component)
                connectivity[triangle * 3U + component] = triangles[triangle * 3U + component];
        }
        offsets[triangleCount] = triangleCount * 3U;
    });

    m_data = vtkSmartPointer<vtkPolyData>::New();
    m_data->SetPoints(m_points);
    m_data->SetPolys(m_triangles);
    m_mapper->SetInputData(m_data);
    applyActorOptions();
    applyMeshColorMapping(pointCount);
    m_data->Modified();
    invalidateCache();
}

void SurfaceRenderPath::appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const
{
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_pointIds, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_validIndices, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_rangeGeometry.xyz, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_rangeGeometry.heights, true);
    if (m_rangeGeometry.topology) {
        const auto& topology = *m_rangeGeometry.topology;
        GraphicsDiagnosticBuffers::addVector(buffers.spans, topology.pointIds, true);
        GraphicsDiagnosticBuffers::addVector(buffers.spans, topology.validIndices, true);
        GraphicsDiagnosticBuffers::addVector(buffers.spans, topology.renderable, true);
        std::visit([&](const auto& cells) {
            GraphicsDiagnosticBuffers::addVector(buffers.spans, cells.offsets, true);
            GraphicsDiagnosticBuffers::addVector(buffers.spans, cells.connectivity, true);
        }, topology.cells);
    }
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_meshXyz, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_meshScalars, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_meshHeightScalars, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_meshRgb, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_rangeGeometry.intensity, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_rangeGeometry.confidence, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_rangeGeometry.rgb, true);
    for (const ScalarField& field : m_meshScalarFields) GraphicsDiagnosticBuffers::addVector(buffers.spans, field.values, true);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_scalars);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_mappingScalars);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_colors);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_scalarImageValues);
    GraphicsDiagnosticBuffers::addPolyData(buffers.spans, polyData());
}
