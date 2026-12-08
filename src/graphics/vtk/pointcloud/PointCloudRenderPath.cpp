#include "engine/GraphicsDiagnosticBuffers.h"
#include "PointCloudRenderPath.h"

#include "graphics/vtk/VtkScalarColorMapping.h"
#include "graphics/vtk/VtkCellStorage.h"

#include <vtkActor.h>
#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkFloatArray.h>
#include <vtkLookupTable.h>
#include <vtkMath.h>
#include <vtkObjectFactory.h>
#include <vtkOpenGLHelper.h>
#include <vtkOpenGLPolyDataMapper.h>
#include <vtkOpenGLVertexBufferObjectGroup.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkShader.h>
#include <vtkShaderProgram.h>
#include <vtkUnsignedCharArray.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

#include <omp.h>

namespace
{
/**
 * @brief Point count at which the point-cloud preparation scans may use OpenMP.
 * @details The preparation scans run on the GUI thread, and serial preparation stays
 *          below roughly 2 ms up to 1M points. Avoiding OpenMP below 2M points prevents
 *          worker-pool spin-wait CPU overhead on 200k-1M live streams while keeping
 *          bounded 8-thread acceleration for multi-million-point clouds.
 */
constexpr std::size_t kParallelPointThreshold = 2'000'000U;
/** @brief Points per static OpenMP chunk; each chunk is a thread's private range. */
constexpr std::size_t kPrepChunkPoints = 65'536U;
/**
 * @brief Thread budget of one point-cloud preparation scan.
 * @details The scan competes with the bounded presentation-ingress work on the GUI
 *          thread; capping at 8 keeps one frame's preparation inside that budget.
 */
constexpr int kMaxPointCloudPrepThreads = 8;

/** @brief Finite xyz bounds and Z range of one point-cloud upload. */
struct XyzScanSummary
{
    bool hasBounds = false;
    std::array<double, 6> bounds{};
    bool hasZ = false;
    double minZ = 0.0;
    double maxZ = 1.0;
};

/**
 * @brief Accumulates finite xyz bounds, the finite Z range, and optional Height scalars.
 *
 * @param xyz Interleaved xyz triplets.
 * @param begin First point index of this range.
 * @param end One past the last point index of this range.
 * @param heightsOut When non-null, receives the Z component of every point (NaN included).
 * @param low Six accumulators: min/max x, y and z.
 * @param high Six accumulators paired with @p low.
 * @return False when no point has three finite coordinates; the Z range may still exist.
 *
 * @details Bounds use only points whose three coordinates are finite. An invalid
 *          sample must not shape the camera fit: vtkPoints::GetBounds() keeps a
 *          partly invalid triplet's finite components and every infinity, which
 *          would widen the view for data that is not rendered.
 */
bool accumulateXyzRange(const float* xyz, const std::size_t begin, const std::size_t end,
                        float* heightsOut, std::array<float, 6>& low,
                        std::array<float, 6>& high) noexcept
{
    constexpr float kHighest = std::numeric_limits<float>::max();
    constexpr float kPositiveInfinity = std::numeric_limits<float>::infinity();
    for (std::size_t point = begin; point < end; ++point)
    {
        const float x = xyz[point * 3U];
        const float y = xyz[point * 3U + 1U];
        const float z = xyz[point * 3U + 2U];
        if (heightsOut != nullptr)
        {
            heightsOut[point] = z;
        }
        // False for NaN and for both infinities; a partial-finite triplet keeps its Z.
        const bool finite = (std::fabs(x) <= kHighest) && (std::fabs(y) <= kHighest)
            && (std::fabs(z) <= kHighest);
        low[0] = std::min(low[0], finite ? x : kPositiveInfinity);
        high[0] = std::max(high[0], finite ? x : -kPositiveInfinity);
        low[1] = std::min(low[1], finite ? y : kPositiveInfinity);
        high[1] = std::max(high[1], finite ? y : -kPositiveInfinity);
        low[2] = std::min(low[2], finite ? z : kPositiveInfinity);
        high[2] = std::max(high[2], finite ? z : -kPositiveInfinity);
        const bool finiteZ = std::fabs(z) <= kHighest;
        low[3] = std::min(low[3], finiteZ ? z : kPositiveInfinity);
        high[3] = std::max(high[3], finiteZ ? z : -kPositiveInfinity);
    }
    return low[0] <= high[0] && low[1] <= high[1] && low[2] <= high[2];
}

/**
 * @brief Scans xyz bounds, the finite Z range and optional Height scalars in one pass.
 *
 * @details Uses bounded OpenMP (kParallelPointThreshold, kMaxPointCloudPrepThreads)
 *          over static chunks; each thread merges its six min/max accumulators in one
 *          critical section. Below the threshold the same scan runs serially.
 */
[[nodiscard]] XyzScanSummary scanXyzBoundsAndHeights(const float* xyz, const std::size_t pointCount,
                                                     float* heightsOut)
{
    XyzScanSummary summary;
    if (xyz == nullptr || pointCount == 0)
    {
        return summary;
    }

    constexpr float kPositiveInfinity = std::numeric_limits<float>::infinity();
    const int chunkCount = static_cast<int>((pointCount + kPrepChunkPoints - 1U) / kPrepChunkPoints);
    const int threads = std::min(std::clamp(omp_get_max_threads(), 1, kMaxPointCloudPrepThreads),
                                 std::max(1, chunkCount));
    std::array<float, 6> low{kPositiveInfinity, kPositiveInfinity, kPositiveInfinity,
                             kPositiveInfinity, kPositiveInfinity, kPositiveInfinity};
    std::array<float, 6> high{-kPositiveInfinity, -kPositiveInfinity, -kPositiveInfinity,
                              -kPositiveInfinity, -kPositiveInfinity, -kPositiveInfinity};
    bool hasBounds = false;

    if (pointCount >= kParallelPointThreshold && threads > 1)
    {
        std::array<float, 6> mergedLow = low;
        std::array<float, 6> mergedHigh = high;
#pragma omp parallel num_threads(threads)
        {
            std::array<float, 6> localLow = low;
            std::array<float, 6> localHigh = high;
#pragma omp for schedule(static)
            for (int chunk = 0; chunk < chunkCount; ++chunk)
            {
                const std::size_t begin = static_cast<std::size_t>(chunk) * kPrepChunkPoints;
                const std::size_t end = std::min(begin + kPrepChunkPoints, pointCount);
                accumulateXyzRange(xyz, begin, end, heightsOut, localLow, localHigh);
            }
#pragma omp critical
            {
                for (std::size_t component = 0; component < mergedLow.size(); ++component)
                {
                    mergedLow[component] = std::min(mergedLow[component], localLow[component]);
                    mergedHigh[component] = std::max(mergedHigh[component], localHigh[component]);
                }
            }
        }
        low = mergedLow;
        high = mergedHigh;
        hasBounds = low[0] <= high[0] && low[1] <= high[1] && low[2] <= high[2];
    }
    else
    {
        hasBounds = accumulateXyzRange(xyz, 0, pointCount, heightsOut, low, high);
    }

    summary.hasBounds = hasBounds;
    if (hasBounds)
    {
        summary.bounds = {static_cast<double>(low[0]), static_cast<double>(high[0]),
                          static_cast<double>(low[1]), static_cast<double>(high[1]),
                          static_cast<double>(low[2]), static_cast<double>(high[2])};
    }
    summary.hasZ = low[3] <= high[3];
    if (summary.hasZ)
    {
        summary.minZ = static_cast<double>(low[3]);
        summary.maxZ = static_cast<double>(high[3]);
    }
    return summary;
}

/**
 * @brief Scans a finite scalar range with the same bounded OpenMP rule as the xyz pass.
 * @return False for an empty or all-non-finite buffer; the outputs are then untouched.
 */
[[nodiscard]] bool scanFiniteRangeBounded(const float* values, const std::size_t count,
                                          double& minValue, double& maxValue)
{
    if (values == nullptr || count == 0)
    {
        return false;
    }
    if (count < kParallelPointThreshold)
    {
        return scanFiniteRange(values, count, minValue, maxValue);
    }

    constexpr float kHighest = std::numeric_limits<float>::max();
    constexpr float kPositiveInfinity = std::numeric_limits<float>::infinity();
    const int chunkCount = static_cast<int>((count + kPrepChunkPoints - 1U) / kPrepChunkPoints);
    const int threads = std::min(std::clamp(omp_get_max_threads(), 1, kMaxPointCloudPrepThreads),
                                 std::max(1, chunkCount));
    float low = kPositiveInfinity;
    float high = -kPositiveInfinity;

    if (threads > 1)
    {
        float mergedLow = low;
        float mergedHigh = high;
#pragma omp parallel num_threads(threads)
        {
            float localLow = kPositiveInfinity;
            float localHigh = -kPositiveInfinity;
#pragma omp for schedule(static)
            for (int chunk = 0; chunk < chunkCount; ++chunk)
            {
                const std::size_t begin = static_cast<std::size_t>(chunk) * kPrepChunkPoints;
                const std::size_t end = std::min(begin + kPrepChunkPoints, count);
                for (std::size_t index = begin; index < end; ++index)
                {
                    const float value = values[index];
                    const bool finite = std::fabs(value) <= kHighest;
                    localLow = std::min(localLow, finite ? value : kPositiveInfinity);
                    localHigh = std::max(localHigh, finite ? value : -kPositiveInfinity);
                }
            }
#pragma omp critical
            {
                mergedLow = std::min(mergedLow, localLow);
                mergedHigh = std::max(mergedHigh, localHigh);
            }
        }
        low = mergedLow;
        high = mergedHigh;
    }
    else
    {
        for (std::size_t index = 0; index < count; ++index)
        {
            const float value = values[index];
            const bool finite = std::fabs(value) <= kHighest;
            low = std::min(low, finite ? value : kPositiveInfinity);
            high = std::max(high, finite ? value : -kPositiveInfinity);
        }
    }

    if (!(low <= high))
    {
        return false;
    }
    minValue = static_cast<double>(low);
    maxValue = static_cast<double>(high);
    return true;
}

/**
 * @brief Returns true when the vertex shader's float32 uniforms preserve the LUT bounds without endpoint rounding.
 *
 * @details Point-cloud Z coordinates are already 32-bit floats, so observed float point-cloud
 *          ranges (FrameAuto and representable FirstFrame) and float32-exact Fixed bounds
 *          round-trip cleanly through float uniforms. Requiring exact float32 endpoints prevents
 *          whole-range shift or collapse (such as close or rounded Fixed bounds like
 *          [1000.00001, 1001.00001], [999.99998, 1000.00002], [20000001, 20000021], or
 *          high-offset constant FirstFrame pins), falling back to the CPU lookup table when
 *          endpoints round or the span risks float overflow/FTZ. On any GPU-mapped range,
 *          individual samples within float32 rounding width of a bin boundary can still land
 *          in an adjacent LUT bin (~4/255 channel difference vs the double CPU LUT).
 */
[[nodiscard]] bool canRepresentHeightRangeInFloatShader(const double minValue,
                                                       const double maxValue) noexcept
{
    if (!std::isfinite(minValue) || !std::isfinite(maxValue) || !(maxValue > minValue))
    {
        return false;
    }

    const double doubleSpan = maxValue - minValue;
    if (!std::isfinite(doubleSpan) || !(doubleSpan > 0.0))
    {
        return false;
    }

    // Keep float subtraction and GPU reciprocal well clear of overflow and subnormal FTZ.
    constexpr double kMaxSafeEndpoint = static_cast<double>(std::numeric_limits<float>::max()) * 0.25;
    if (std::fabs(minValue) > kMaxSafeEndpoint || std::fabs(maxValue) > kMaxSafeEndpoint)
    {
        return false;
    }

    const float floatMin = static_cast<float>(minValue);
    const float floatMax = static_cast<float>(maxValue);
    const float floatSpan = floatMax - floatMin;
    constexpr float kMinSafeSpan = std::numeric_limits<float>::min() * 256.0F;
    if (!std::isfinite(floatMin) || !std::isfinite(floatMax) || !std::isfinite(floatSpan)
        || !(floatSpan >= kMinSafeSpan))
    {
        return false;
    }

    // Require exact float32 endpoints so uniform conversion never shifts or collapses the
    // range bounds. Observed float point-cloud ranges (FrameAuto and representable
    // FirstFrame) and float32-exact Fixed bounds stay on the GPU; rounded double endpoints
    // fall back to the CPU lookup table.
    return static_cast<double>(floatMin) == minValue && static_cast<double>(floatMax) == maxValue;
}

/**
 * @brief Point-cloud mapper that caches the uploaded bounds and can color Height on the GPU.
 *
 * @details The path owns the finite xyz bounds and the finite Z range, so the mapper
 *          never rescans the 10M-point input for a camera fit. When the display can
 *          evaluate the 256-entry Rainbow ramp on the GPU (raw coordinates, points,
 *          no selection, scalar mapping, float32-exact bounds), the vertex shader samples
 *          the same ramp from Z instead of converting every point's color on the GUI thread.
 */
class PointCloudPolyDataMapper final : public vtkOpenGLPolyDataMapper
{
public:
    static PointCloudPolyDataMapper* New();
    vtkTypeMacro(PointCloudPolyDataMapper, vtkOpenGLPolyDataMapper);

    /** @brief Stores the bounds of the current upload so ComputeBounds() copies them. */
    void setCachedBounds(const std::array<double, 6>& bounds, const bool valid) noexcept
    {
        m_hasCachedBoundsData = true;
        m_hasCachedBounds = valid;
        m_cachedBounds = bounds;
    }

    /** @brief Drops the upload bounds so the next ComputeBounds() defers to the input. */
    void clearCachedBounds() noexcept
    {
        m_hasCachedBoundsData = false;
        m_hasCachedBounds = false;
    }

    /** @brief Enables or disables GPU Height coloring and invalidates buffers and shaders. */
    void setGpuHeightColoringEnabled(const bool enabled)
    {
        if (m_gpuHeightColoringEnabled == enabled)
        {
            return;
        }
        m_gpuHeightColoringEnabled = enabled;
        m_gpuHeightModeMTime.Modified();
        this->Modified();
    }

    /** @brief Whether the mapper/actor/range state lets the vertex shader color Height cleanly. */
    [[nodiscard]] bool gpuHeightBufferActive() const
    {
        // DrawingSelection is deliberately not checked here: vtkOpenGLPolyDataMapper's
        // RenderPieceDraw leaves this->DrawingSelection = true at the end of every draw pass
        // until the next draw pass, which is after BuildBufferObjects() -> MapScalars() has run.
        if (!m_gpuHeightColoringEnabled || this->ScalarVisibility == 0
            || this->ColorMode != VTK_COLOR_MODE_MAP_SCALARS
            || m_shiftScaleMethod != vtkPolyDataMapper::DISABLE_SHIFT_SCALE)
        {
            return false;
        }
        const auto range = effectiveHeightRange();
        return canRepresentHeightRangeInFloatShader(range[0], range[1]);
    }

    /** @brief Whether the current draw pass can replace the shader color with GPU Height lookup. */
    [[nodiscard]] bool gpuHeightShaderActive(vtkActor* act) const
    {
        return gpuHeightBufferActive() && !this->DrawingSelection && !this->DrawingVertices
            && (this->VBOs == nullptr || this->VBOs->GetNumberOfComponents("scalarColor") == 0)
            && (act == nullptr || act->GetProperty() == nullptr
                || !act->GetProperty()->GetRenderPointsAsSpheres());
    }

    void ReleaseGraphicsResources(vtkWindow* win) override;

    void SetVBOShiftScaleMethod(int method) override
    {
        m_shiftScaleMethod = method;
        this->Superclass::SetVBOShiftScaleMethod(method);
    }

    vtkUnsignedCharArray* MapScalars(double alpha) override;
    vtkUnsignedCharArray* MapScalars(double alpha, int& cellFlag) override;
    vtkUnsignedCharArray* MapScalars(vtkDataSet* input, double alpha) override;
    vtkUnsignedCharArray* MapScalars(vtkDataSet* input, double alpha, int& cellFlag) override;

protected:
    PointCloudPolyDataMapper() = default;
    ~PointCloudPolyDataMapper() override = default;

    void ComputeBounds() override;
    void BuildBufferObjects(vtkRenderer* ren, vtkActor* act) override;
    bool GetNeedToRebuildBufferObjects(vtkRenderer* ren, vtkActor* act) override;
    bool GetNeedToRebuildShaders(vtkOpenGLHelper& cellBO, vtkRenderer* ren, vtkActor* act) override;
    void UpdateShaders(vtkOpenGLHelper& cellBO, vtkRenderer* ren, vtkActor* act) override;
    void ReplaceShaderColor(std::map<vtkShader::Type, vtkShader*> shaders, vtkRenderer* ren,
                            vtkActor* act) override;
    void SetMapperShaderParameters(vtkOpenGLHelper& cellBO, vtkRenderer* ren, vtkActor* act) override;

private:
    /** Drops the CPU color array the GPU path replaced so it cannot leak its last buffer. */
    void clearMappedColors();

    /** @brief LUT or scalar range the mapper actually maps, matching VTK's own precedence. */
    [[nodiscard]] std::array<double, 2> effectiveHeightRange() const;

    vtkTimeStamp m_gpuHeightModeMTime;
    bool m_gpuHeightColoringEnabled = false;
    int m_shiftScaleMethod = vtkPolyDataMapper::AUTO_SHIFT_SCALE;
    /** Whether the last VBO build ran the GPU Height path; a null value means "not built yet". */
    std::optional<bool> m_vboBuiltForGpuHeight;
    /** Per-helper record of whether its last shader build ran the GPU Height path. */
    std::unordered_map<const vtkOpenGLHelper*, bool> m_shaderBuiltForGpuHeight;
    bool m_hasCachedBoundsData = false;
    bool m_hasCachedBounds = false;
    std::array<double, 6> m_cachedBounds{};
};

vtkStandardNewMacro(PointCloudPolyDataMapper);

void PointCloudPolyDataMapper::clearMappedColors()
{
    if (this->Colors != nullptr)
    {
        this->Colors->UnRegister(this);
        this->Colors = nullptr;
    }
}

std::array<double, 2> PointCloudPolyDataMapper::effectiveHeightRange() const
{
    if (this->UseLookupTableScalarRange && this->LookupTable != nullptr)
    {
        const double* tableRange = this->LookupTable->GetRange();
        return {tableRange[0], tableRange[1]};
    }
    return {this->ScalarRange[0], this->ScalarRange[1]};
}

void PointCloudPolyDataMapper::ReleaseGraphicsResources(vtkWindow* win)
{
    m_vboBuiltForGpuHeight.reset();
    m_shaderBuiltForGpuHeight.clear();
    this->Superclass::ReleaseGraphicsResources(win);
}

vtkUnsignedCharArray* PointCloudPolyDataMapper::MapScalars(const double alpha)
{
    if (gpuHeightBufferActive())
    {
        clearMappedColors();
        return nullptr;
    }
    return this->Superclass::MapScalars(alpha);
}

vtkUnsignedCharArray* PointCloudPolyDataMapper::MapScalars(const double alpha, int& cellFlag)
{
    if (gpuHeightBufferActive())
    {
        clearMappedColors();
        cellFlag = 0;
        return nullptr;
    }
    return this->Superclass::MapScalars(alpha, cellFlag);
}

vtkUnsignedCharArray* PointCloudPolyDataMapper::MapScalars(vtkDataSet* input, const double alpha)
{
    if (gpuHeightBufferActive())
    {
        clearMappedColors();
        return nullptr;
    }
    return this->Superclass::MapScalars(input, alpha);
}

vtkUnsignedCharArray* PointCloudPolyDataMapper::MapScalars(vtkDataSet* input, const double alpha,
                                                          int& cellFlag)
{
    if (gpuHeightBufferActive())
    {
        clearMappedColors();
        cellFlag = 0;
        return nullptr;
    }
    return this->Superclass::MapScalars(input, alpha, cellFlag);
}

void PointCloudPolyDataMapper::ComputeBounds()
{
    if (m_hasCachedBoundsData)
    {
        if (m_hasCachedBounds)
        {
            std::copy(m_cachedBounds.begin(), m_cachedBounds.end(), this->Bounds);
        }
        else
        {
            vtkMath::UninitializeBounds(this->Bounds);
        }
        return;
    }
    this->Superclass::ComputeBounds();
}

bool PointCloudPolyDataMapper::GetNeedToRebuildBufferObjects(vtkRenderer* ren, vtkActor* act)
{
    // The superclass keeps VBOBuildState in sync, so it must always run.
    const bool baseNeedsRebuild = this->Superclass::GetNeedToRebuildBufferObjects(ren, act);
    const bool gpuActive = gpuHeightBufferActive();
    const bool modeChanged = !m_vboBuiltForGpuHeight.has_value()
        || *m_vboBuiltForGpuHeight != gpuActive;
    return baseNeedsRebuild || m_gpuHeightModeMTime > this->VBOBuildTime || modeChanged;
}

void PointCloudPolyDataMapper::BuildBufferObjects(vtkRenderer* ren, vtkActor* act)
{
    const bool gpuActive = gpuHeightBufferActive();
    this->Superclass::BuildBufferObjects(ren, act);
    m_vboBuiltForGpuHeight = gpuActive;
}

bool PointCloudPolyDataMapper::GetNeedToRebuildShaders(vtkOpenGLHelper& cellBO, vtkRenderer* ren,
                                                      vtkActor* act)
{
    // The superclass initializes PrimitiveInfo[&cellBO] light complexity and ShaderChangeValue
    // on Frame 1, so it must always run.
    const bool baseNeedsRebuild = this->Superclass::GetNeedToRebuildShaders(cellBO, ren, act);
    const bool gpuActive = gpuHeightShaderActive(act);
    const auto it = m_shaderBuiltForGpuHeight.find(&cellBO);
    const bool modeChanged = it == m_shaderBuiltForGpuHeight.end() || it->second != gpuActive;
    return baseNeedsRebuild || m_gpuHeightModeMTime > cellBO.ShaderSourceTime || modeChanged;
}

void PointCloudPolyDataMapper::UpdateShaders(vtkOpenGLHelper& cellBO, vtkRenderer* ren,
                                             vtkActor* act)
{
    const bool gpuActive = gpuHeightShaderActive(act);
    this->Superclass::UpdateShaders(cellBO, ren, act);
    if (cellBO.Program != nullptr)
    {
        m_shaderBuiltForGpuHeight[&cellBO] = gpuActive;
    }
    else
    {
        m_shaderBuiltForGpuHeight.erase(&cellBO);
    }
}

void PointCloudPolyDataMapper::ReplaceShaderColor(std::map<vtkShader::Type, vtkShader*> shaders,
                                                  vtkRenderer* ren, vtkActor* act)
{
    if (!gpuHeightShaderActive(act))
    {
        this->Superclass::ReplaceShaderColor(shaders, ren, act);
        return;
    }

    if (vtkShader* vertex = shaders[vtkShader::Vertex]; vertex != nullptr)
    {
        std::string source = vertex->GetSource();
        vtkShaderProgram::Substitute(source, "//VTK::Color::Dec", R"glsl(
uniform vec2 uHeightRange;
uniform vec3 uInvalidDataColor;
out vec4 vertexColorVSOutput;
vec3 geSampleRainbow(float value)
{
  if (isnan(value) || isinf(value))
  {
    return uInvalidDataColor;
  }
  float span = uHeightRange.y - uHeightRange.x;
  float t = span > 0.0 ? clamp((value - uHeightRange.x) / span, 0.0, 1.0) : 0.0;
  float bin = clamp(floor(t * 256.0), 0.0, 255.0);
  // Subtract before dividing so bin == 255 is exact 0.0 even when GPU fast-math
  // evaluates (255.0 / 255.0) as 255.0 * (1.0 / 255.0) > 1.0.
  float scaledHue = clamp((4.0 * (255.0 - bin)) / 255.0, 0.0, 4.0);
  int sector = int(floor(scaledHue));
  float frac = scaledHue - floor(scaledHue);
  if (sector <= 0) return vec3(1.0, frac, 0.0);
  if (sector == 1) return vec3(1.0 - frac, 1.0, 0.0);
  if (sector == 2) return vec3(0.0, 1.0, frac);
  if (sector == 3) return vec3(0.0, 1.0 - frac, 1.0);
  if (sector == 4) return vec3(frac, 0.0, 1.0);
  return vec3(1.0, 0.0, 1.0 - frac);
})glsl");
        vtkShaderProgram::Substitute(source, "//VTK::Color::Impl",
                                     "vertexColorVSOutput = vec4(geSampleRainbow(vertexMC.z), 1.0);");
        vertex->SetSource(source);
    }

    if (vtkShader* fragment = shaders[vtkShader::Fragment]; fragment != nullptr)
    {
        std::string source = fragment->GetSource();
        vtkShaderProgram::Substitute(source, "//VTK::Color::Dec",
                                     "in vec4 vertexColorVSOutput;\n//VTK::Color::Dec");
        vtkShaderProgram::Substitute(source, "//VTK::Color::Impl", R"glsl(//VTK::Color::Impl
  ambientColor = ambientIntensity * vertexColorVSOutput.rgb;
  diffuseColor = diffuseIntensity * vertexColorVSOutput.rgb;
  opacity = opacity * vertexColorVSOutput.a;
)glsl");
        fragment->SetSource(source);
    }

    // Keeps the material uniforms and backface handling the VTK template expects;
    // the fragment color implementation above runs after the base assignment.
    this->Superclass::ReplaceShaderColor(shaders, ren, act);
}

void PointCloudPolyDataMapper::SetMapperShaderParameters(vtkOpenGLHelper& cellBO, vtkRenderer* ren,
                                                         vtkActor* act)
{
    this->Superclass::SetMapperShaderParameters(cellBO, ren, act);
    if (!gpuHeightShaderActive(act) || cellBO.Program == nullptr)
    {
        return;
    }

    const auto range = effectiveHeightRange();
    if (cellBO.Program->IsUniformUsed("uHeightRange"))
    {
        const float uniformRange[2] = {static_cast<float>(range[0]), static_cast<float>(range[1])};
        cellBO.Program->SetUniform2f("uHeightRange", uniformRange);
    }
    if (cellBO.Program->IsUniformUsed("uInvalidDataColor"))
    {
        const float nanColor[3] = {
            static_cast<float>(kInvalidDataColor[0]),
            static_cast<float>(kInvalidDataColor[1]),
            static_cast<float>(kInvalidDataColor[2])};
        cellBO.Program->SetUniform3f("uInvalidDataColor", nanColor);
    }
}
} // namespace

PointCloudRenderPath::PointCloudRenderPath()
    : m_data(vtkSmartPointer<vtkPolyData>::New())
    , m_points(vtkSmartPointer<vtkPoints>::New())
    , m_coordinates(vtkSmartPointer<vtkFloatArray>::New())
    , m_colors(vtkSmartPointer<vtkUnsignedCharArray>::New())
    , m_scalars(vtkSmartPointer<vtkFloatArray>::New())
    , m_vertices(vtkSmartPointer<vtkCellArray>::New())
    , m_mapper(vtkSmartPointer<PointCloudPolyDataMapper>::New())
    , m_actor(vtkSmartPointer<vtkActor>::New())
    , m_lookupTable(vtkSmartPointer<vtkLookupTable>::New())
{
    m_coordinates->SetName("XYZ");
    m_coordinates->SetNumberOfComponents(3);
    m_points->SetData(m_coordinates);

    m_colors->SetName("RGB");
    m_colors->SetNumberOfComponents(3);
    m_scalars->SetName("Scalar");
    m_scalars->SetNumberOfComponents(1);

    m_data->SetPoints(m_points);
    m_data->SetVerts(m_vertices);

    m_lookupTable->SetNumberOfTableValues(256);
    fillRainbowLookupTable(*m_lookupTable);

    m_mapper->SetInputData(m_data);
    m_mapper->SetLookupTable(m_lookupTable);
    m_mapper->UseLookupTableScalarRangeOn();
    // Shift/scale follows PointCloudRenderOptions::recenterCoordinates, which
    // is off by default: VTK's automatic mode rescans and converts the
    // coordinates of every uploaded frame on the GUI thread (GE-46).
    m_mapper->SetVBOShiftScaleMethod(vtkPolyDataMapper::DISABLE_SHIFT_SCALE);
    m_mapper->InterpolateScalarsBeforeMappingOff();

    m_actor->SetMapper(m_mapper);
    applyActorOptions();
}

void PointCloudRenderPath::clear()
{
    m_xyz = {};
    m_rgb = {};
    m_scalarFields.clear();
    m_heightScalars.clear();
    m_pointCount = 0;
    m_boundPointCount = 0;
    m_boundHasRgb = false;
    m_heightScalarsDirty = false;
    m_resolvedHeightActive = false;
    m_hasCachedBounds = false;
    m_cachedBounds = {};
    m_hasCachedZRange = false;
    m_cachedZMin = 0.0;
    m_cachedZMax = 1.0;
    // A cleared view starts a new stream; FirstFrame must pin again, matching
    // SurfaceRenderPath::clear().
    m_hasPinnedScalarRange = false;
    resetLiveData();
}

void PointCloudRenderPath::setPointCloud(const PointCloudData& cloud)
{
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    const bool hasRgb = cloud.rgb.size() == pointCount * 3U;

    m_xyz = cloud.xyz;
    m_rgb = hasRgb ? cloud.rgb : GraphicsSpan<std::uint8_t>();
    m_scalarFields = cloud.scalarFields;
    bindOwnedArrays(pointCount, hasRgb);
}

void PointCloudRenderPath::setPointCloud(PointCloudData&& cloud)
{
    const std::size_t pointCount = cloud.xyz.size() / 3U;
    const bool hasRgb = cloud.rgb.size() == pointCount * 3U;

    m_xyz = std::move(cloud.xyz);
    m_rgb = hasRgb ? std::move(cloud.rgb) : GraphicsSpan<std::uint8_t>();
    m_scalarFields = std::move(cloud.scalarFields);
    bindOwnedArrays(pointCount, hasRgb);
}

void PointCloudRenderPath::setRenderOptions(const PointCloudRenderOptions& options)
{
    if (m_renderOptions == options) return;
    const bool scalarPolicyChanged = m_renderOptions.scalarRangeMode != options.scalarRangeMode
        || m_renderOptions.rainbowRanges != options.rainbowRanges
        || m_renderOptions.colorMode != options.colorMode
        || m_renderOptions.scalarSource != options.scalarSource;
    const bool recenteringChanged = m_renderOptions.recenterCoordinates != options.recenterCoordinates;
    m_renderOptions = options;
    if (scalarPolicyChanged)
    {
        m_hasPinnedScalarRange = false;
    }
    if (recenteringChanged)
    {
        applyCoordinateRecentering();
    }
    if (scalarPolicyChanged) fillRainbowLookupTable(*m_lookupTable);
    applyActorOptions();
    if (scalarPolicyChanged) refreshColorMapping();
}

bool PointCloudRenderPath::hasData() const noexcept
{
    return m_data != nullptr && m_data->GetNumberOfPoints() > 0;
}

vtkActor* PointCloudRenderPath::actor() const noexcept
{
    return m_actor;
}

vtkPolyData* PointCloudRenderPath::polyData() const noexcept
{
    return m_data;
}

const PointCloudRenderOptions& PointCloudRenderPath::renderOptions() const noexcept
{
    return m_renderOptions;
}

void PointCloudRenderPath::resetLiveData()
{
    m_data = vtkSmartPointer<vtkPolyData>::New();
    m_points = vtkSmartPointer<vtkPoints>::New();
    m_coordinates = vtkSmartPointer<vtkFloatArray>::New();
    m_colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
    m_scalars = vtkSmartPointer<vtkFloatArray>::New();
    m_vertices = vtkSmartPointer<vtkCellArray>::New();

    m_coordinates->SetName("XYZ");
    m_coordinates->SetNumberOfComponents(3);
    m_points->SetData(m_coordinates);
    m_colors->SetName("RGB");
    m_colors->SetNumberOfComponents(3);
    m_scalars->SetName("Scalar");
    m_scalars->SetNumberOfComponents(1);

    m_data->SetPoints(m_points);
    m_data->SetVerts(m_vertices);
    m_data->GetPointData()->SetScalars(nullptr);
    m_mapper->SetInputData(m_data);
    m_mapper->StaticOff();
    m_boundPointCount = 0;
    m_boundHasRgb = false;
    m_heightScalarsDirty = false;
    m_resolvedHeightActive = false;
    m_hasCachedBounds = false;
    m_cachedBounds = {};
    m_hasCachedZRange = false;
    m_cachedZMin = 0.0;
    m_cachedZMax = 1.0;
    if (auto* mapper = PointCloudPolyDataMapper::SafeDownCast(m_mapper.GetPointer()))
    {
        mapper->clearCachedBounds();
        mapper->setGpuHeightColoringEnabled(false);
    }
    applyActorOptions();
}

void PointCloudRenderPath::bindOwnedArrays(const std::size_t pointCount, const bool hasRgb)
{
    const bool layoutChanged = m_boundPointCount != pointCount || m_boundHasRgb != hasRgb;
    m_pointCount = pointCount;
    m_mapper->StaticOff();
    m_coordinates->SetArray(const_cast<float*>(std::as_const(m_xyz).data()), static_cast<vtkIdType>(m_xyz.size()), 1);

    if (hasRgb)
    {
        m_colors->SetArray(const_cast<std::uint8_t*>(std::as_const(m_rgb).data()), static_cast<vtkIdType>(m_rgb.size()), 1);
    }

    if (layoutChanged)
    {
        m_points->SetData(m_coordinates);
        m_data->SetPoints(m_points);
        rebuildVertexCells(pointCount);
        m_data->SetVerts(m_vertices);
        m_boundPointCount = pointCount;
        m_boundHasRgb = hasRgb;
    }

    auto* mapper = PointCloudPolyDataMapper::SafeDownCast(m_mapper.GetPointer());
    const bool hasHeight = pointCount > 0 && m_xyz.size() == pointCount * 3U;
    const bool resolvedHeight = hasHeight
        && resolveColorSource(m_renderOptions, hasRgb, hasSelectedScalarValues(), hasHeight)
            == ResolvedColorSource::Height;
    if (hasHeight)
    {
        if (resolvedHeight)
        {
            m_heightScalars.resize(pointCount);
        }
        // One pass derives the bounds the mapper caches, the finite Z range Height
        // reuses, and (when Height is shown now) the Height scalars themselves.
        const XyzScanSummary summary = scanXyzBoundsAndHeights(
            m_xyz.data(), pointCount, resolvedHeight ? m_heightScalars.data() : nullptr);
        m_heightScalarsDirty = !resolvedHeight;
        m_hasCachedBounds = summary.hasBounds;
        m_cachedBounds = summary.bounds;
        m_hasCachedZRange = summary.hasZ;
        m_cachedZMin = summary.minZ;
        m_cachedZMax = summary.maxZ;
        if (mapper != nullptr)
        {
            mapper->setCachedBounds(m_cachedBounds, m_hasCachedBounds);
        }
    }
    else
    {
        m_heightScalars.clear();
        m_heightScalarsDirty = false;
        m_hasCachedBounds = false;
        m_cachedBounds = {};
        m_hasCachedZRange = false;
        m_cachedZMin = 0.0;
        m_cachedZMax = 1.0;
        if (mapper != nullptr)
        {
            mapper->clearCachedBounds();
        }
    }

    m_coordinates->Modified();
    m_points->Modified();
    if (hasRgb)
    {
        m_colors->Modified();
    }
    refreshColorMapping();
}

void PointCloudRenderPath::rebuildVertexCells(const std::size_t pointCount)
{
    const auto count = static_cast<vtkIdType>(pointCount);
    m_vertices = buildVtkCellStorage(count, count > 0 ? 1 : 0, count,
        [count](auto* offsets, auto* connectivity)
    {
        offsets[0] = 0;
        if (count > 0) {
            offsets[1] = count;
            std::iota(connectivity, connectivity + count, vtkIdType{0});
        }
    });
}

void PointCloudRenderPath::refreshColorMapping()
{
    if (!hasData())
    {
        m_resolvedHeightActive = false;
        updateMapperGpuHeightMode(false);
        return;
    }

    const GraphicsSpan<float>* scalarValues = selectedScalarValues();
    const bool hasRgb = m_rgb.size() == m_pointCount * 3U;
    const bool hasScalar = scalarValues != nullptr && hasSelectedScalarValues();
    // Height comes from XYZ, so it is available whenever points are.
    const bool hasHeight = m_pointCount > 0 && m_xyz.size() == m_pointCount * 3U;
    const ResolvedColorSource resolved = resolveColorSource(m_renderOptions, hasRgb, hasScalar, hasHeight);
    switch (resolved)
    {
    case ResolvedColorSource::Rgb:
        m_resolvedHeightActive = false;
        updateMapperGpuHeightMode(false);
        if (hasRgb)
        {
            m_data->GetPointData()->SetScalars(m_colors);
            applyDirectRgb(*m_mapper);
            break;
        }
        applyUnavailableColor(*m_mapper, *m_actor);
        break;

    case ResolvedColorSource::Scalar:
        m_resolvedHeightActive = false;
        updateMapperGpuHeightMode(false);
        if (hasScalar)
        {
            double minValue = 0.0;
            double maxValue = 1.0;
            // Fixed and an already pinned FirstFrame range do not need a scan this frame.
            const bool needsScan = m_renderOptions.scalarRangeMode == ScalarRangeMode::FrameAuto
                || (m_renderOptions.scalarRangeMode == ScalarRangeMode::FirstFrame
                    && !m_hasPinnedScalarRange);
            const bool hasValues = needsScan
                && scanFiniteRangeBounded(scalarValues->data(), scalarValues->size(), minValue, maxValue);
            applyMappedScalars(*scalarValues, rainbowRangeKeyFor(m_renderOptions.scalarSource),
                               hasValues, minValue, maxValue);
            break;
        }
        applyUnavailableColor(*m_mapper, *m_actor);
        break;

    case ResolvedColorSource::Height:
        if (hasHeight)
        {
            if (m_heightScalarsDirty || m_heightScalars.size() != m_pointCount)
            {
                m_heightScalars.resize(m_pointCount);
                const XyzScanSummary summary =
                    scanXyzBoundsAndHeights(m_xyz.data(), m_pointCount, m_heightScalars.data());
                m_hasCachedBounds = summary.hasBounds;
                m_cachedBounds = summary.bounds;
                m_hasCachedZRange = summary.hasZ;
                m_cachedZMin = summary.minZ;
                m_cachedZMax = summary.maxZ;
                if (auto* mapper = PointCloudPolyDataMapper::SafeDownCast(m_mapper.GetPointer()))
                {
                    mapper->setCachedBounds(m_cachedBounds, m_hasCachedBounds);
                }
                m_heightScalarsDirty = false;
            }
            m_resolvedHeightActive = true;
            // Height reuses the scan that bindOwnedArrays() already ran: no second pass.
            // Map first so the mapper's effective range is current before the GPU mode
            // decides whether that range survives float conversion.
            applyMappedScalars(m_heightScalars, RainbowRangeKey::Height, m_hasCachedZRange,
                               m_cachedZMin, m_cachedZMax);
            updateMapperGpuHeightMode(true);
            break;
        }
        m_resolvedHeightActive = false;
        updateMapperGpuHeightMode(false);
        applyUnavailableColor(*m_mapper, *m_actor);
        break;

    case ResolvedColorSource::Unavailable:
        m_resolvedHeightActive = false;
        updateMapperGpuHeightMode(false);
        applyUnavailableColor(*m_mapper, *m_actor);
        break;
    }

    m_data->Modified();
}

void PointCloudRenderPath::updateMapperGpuHeightMode(const bool resolvedHeight)
{
    auto* mapper = PointCloudPolyDataMapper::SafeDownCast(m_mapper.GetPointer());
    if (mapper == nullptr)
    {
        return;
    }
    // GPU Height coloring rewrites the vertex shader's color path, so it is only
    // valid for raw coordinates, points (not spheres) and the scalar-mapped mode.
    mapper->setGpuHeightColoringEnabled(resolvedHeight && !m_renderOptions.recenterCoordinates
                                        && !m_renderOptions.renderPointsAsSpheres);
}

void PointCloudRenderPath::applyCoordinateRecentering()
{
    m_mapper->SetVBOShiftScaleMethod(m_renderOptions.recenterCoordinates
                                         ? vtkPolyDataMapper::AUTO_SHIFT_SCALE
                                         : vtkPolyDataMapper::DISABLE_SHIFT_SCALE);
    // VTK re-uploads a vertex buffer only when its array changes, and a
    // buffer keeps its last automatic shift/scale after the method is
    // disabled, so it would keep converting every frame. A new array gets
    // a new buffer in the requested mode at the next render.
    auto coordinates = vtkSmartPointer<vtkFloatArray>::New();
    coordinates->SetName("XYZ");
    coordinates->SetNumberOfComponents(3);
    if (!m_xyz.empty())
    {
        coordinates->SetArray(const_cast<float*>(std::as_const(m_xyz).data()), static_cast<vtkIdType>(m_xyz.size()), 1);
    }
    m_coordinates = coordinates;
    m_points->SetData(m_coordinates);
    m_points->Modified();
    // The shift/scale mode decides whether Height can be colored on the GPU.
    updateMapperGpuHeightMode(m_resolvedHeightActive);
}

void PointCloudRenderPath::applyActorOptions()
{
    if (m_actor == nullptr || m_actor->GetProperty() == nullptr)
    {
        return;
    }

    auto* property = m_actor->GetProperty();
    property->SetRepresentationToPoints();
    property->SetPointSize(std::max(PointCloudAppearance::kMinimumPointSize, m_renderOptions.pointSize));
    property->SetOpacity(clampUnit(m_renderOptions.opacity));
    property->SetRenderPointsAsSpheres(m_renderOptions.renderPointsAsSpheres);
    if (m_renderOptions.lighting)
    {
        property->LightingOn();
    }
    else
    {
        property->LightingOff();
    }
    updateMapperGpuHeightMode(m_resolvedHeightActive);
}

void PointCloudRenderPath::applyMappedScalars(const std::vector<float>& values,
                                              const RainbowRangeKey rangeKey,
                                              const bool hasRange,
                                              const double minValue,
                                              const double maxValue)
{
    m_scalars->SetName("Scalar");
    m_scalars->SetNumberOfComponents(1);
    m_scalars->SetArray(const_cast<float*>(values.data()), static_cast<vtkIdType>(values.size()), 1);
    // vtkAOSDataArrayTemplate::SetArray() skips Modified() when the buffer and size match the
    // previous upload, so a pinned FirstFrame CPU update would otherwise reuse stale colors.
    m_scalars->Modified();
    m_data->GetPointData()->SetScalars(m_scalars);
    applyMappedScalarRange(*m_mapper, *m_lookupTable, m_renderOptions, hasRange,
                           minValue, maxValue, rangeKey, m_hasPinnedScalarRange);
}

void PointCloudRenderPath::applyMappedScalars(const GraphicsSpan<float>& values,
                                              const RainbowRangeKey rangeKey,
                                              const bool hasRange,
                                              const double minValue,
                                              const double maxValue)
{
    m_scalars->SetName("Scalar");
    m_scalars->SetNumberOfComponents(1);
    m_scalars->SetArray(const_cast<float*>(values.data()), static_cast<vtkIdType>(values.size()), 1);
    m_scalars->Modified();
    m_data->GetPointData()->SetScalars(m_scalars);
    applyMappedScalarRange(*m_mapper, *m_lookupTable, m_renderOptions, hasRange,
                           minValue, maxValue, rangeKey, m_hasPinnedScalarRange);
}

const GraphicsSpan<float>* PointCloudRenderPath::selectedScalarValues() const noexcept
{
    if (m_renderOptions.scalarSource == ScalarFieldSource::Intensity)
    {
        for (const ScalarField& field : m_scalarFields)
        {
            if (field.name == "Intensity")
            {
                return std::addressof(field.values);
            }
        }
        return nullptr;
    }
    if (m_renderOptions.scalarSource == ScalarFieldSource::Confidence)
    {
        for (const ScalarField& field : m_scalarFields)
        {
            if (field.name == "Confidence")
            {
                return std::addressof(field.values);
            }
        }
        return nullptr;
    }

    if (m_renderOptions.scalarSource == ScalarFieldSource::Scalar && !m_scalarFields.empty())
    {
        return std::addressof(m_scalarFields.front().values);
    }

    return nullptr;
}

bool PointCloudRenderPath::hasSelectedScalarValues() const noexcept
{
    const GraphicsSpan<float>* values = selectedScalarValues();
    return values != nullptr && values->size() == m_pointCount;
}

void PointCloudRenderPath::appendDiagnosticBuffers(GraphicsDiagnosticBuffers& buffers) const
{
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_xyz, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_rgb, true);
    GraphicsDiagnosticBuffers::addVector(buffers.spans, m_heightScalars, true);
    for (const ScalarField& field : m_scalarFields) GraphicsDiagnosticBuffers::addVector(buffers.spans, field.values, true);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_coordinates);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_colors);
    GraphicsDiagnosticBuffers::addDataArray(buffers.spans, m_scalars);
    GraphicsDiagnosticBuffers::addPolyData(buffers.spans, polyData());
}
