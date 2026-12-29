/**
 * @file GraphicsEnginePerfTests.cpp
 * @brief Private GraphicsViewer performance workloads (W1-W9).
 *
 * Built only with GRAPHICSENGINE_BUILD_PERF_TESTS=ON and never registered with
 * ctest. Stages call the real renderer/backends directly. W7 reads the public
 * opt-in diagnostic snapshot; other stages measure around calls. One JSON report
 * is written per invocation; compare reports with tests/perf/compare_perf.py.
 *
 * Metrics per stage and run: wall-time p50/p95/p99/mean, process CPU time,
 * C++ operator-new allocation count/bytes (QImage and malloc() are not
 * counted; on Windows only allocations from this executable are counted),
 * cumulative peak RSS, and an output hash that must stay identical for
 * behavior-neutral changes.
 */

#include "engine/GraphicsViewer.h"
#include "PerfPresentation.h"
#include "engine/GraphicsFileDialog.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/GraphicsImageScalar.h"
#include "engine/GraphicsMessageBox.h"
#include "engine/GraphicsPresentation.h"
#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/io/GraphicsSaveProfiler.h"
#include "engine/backends/ImageViewBackend.h"
#include "engine/range/RangeFrameGeometryBuilder.h"
#include "../GraphicsRangeFixture.h"
#include "engine/range/RangeFrameImageConverter.h"
#include "data/detail/GraphicsPreparedRangeSurface.h"
#include "graphics/image/ImageViewWidget.h"
#include "graphics/rhi/RhiDrawCore.h"
#include "graphics/rhi/RhiViewerWidget.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QSettings>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <omp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX // keep std::min/std::max usable after windows.h
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <dlfcn.h>
#include <sys/resource.h>
#endif
#if defined(__APPLE__)
#include <pthread/qos.h>
#include <sys/sysctl.h>
#endif

#ifndef GRAPHICSENGINE_PERF_GIT_DESCRIBE
#define GRAPHICSENGINE_PERF_GIT_DESCRIBE "unknown"
#endif
#ifndef GRAPHICSENGINE_PERF_BUILD_TYPE
#define GRAPHICSENGINE_PERF_BUILD_TYPE "unknown"
#endif

// ---------------------------------------------------------------------------
// C++ allocation counting. Enabled only around measured iterations.
// ---------------------------------------------------------------------------
namespace
{
std::atomic<bool> gCountAllocations{false};
std::atomic<std::uint64_t> gAllocationCount{0};
std::atomic<std::uint64_t> gAllocationBytes{0};

void* countedAllocate(std::size_t size)
{
    if (gCountAllocations.load(std::memory_order_relaxed))
    {
        gAllocationCount.fetch_add(1, std::memory_order_relaxed);
        gAllocationBytes.fetch_add(size, std::memory_order_relaxed);
    }
    if (void* pointer = std::malloc(size == 0 ? 1 : size))
    {
        return pointer;
    }
    throw std::bad_alloc();
}
}

void* operator new(std::size_t size) { return countedAllocate(size); }
void* operator new[](std::size_t size) { return countedAllocate(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    try { return countedAllocate(size); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    try { return countedAllocate(size); } catch (...) { return nullptr; }
}
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete(void* pointer, const std::nothrow_t&) noexcept { std::free(pointer); }
void operator delete[](void* pointer, const std::nothrow_t&) noexcept { std::free(pointer); }

namespace
{
// ---------------------------------------------------------------------------
// Process metrics
// ---------------------------------------------------------------------------
double processCpuMs()
{
#if defined(_WIN32)
    FILETIME creation{}, exitTime{}, kernel{}, user{};
    GetProcessTimes(GetCurrentProcess(), &creation, &exitTime, &kernel, &user);
    const auto toMs = [](const FILETIME& time)
    {
        ULARGE_INTEGER value;
        value.LowPart = time.dwLowDateTime;
        value.HighPart = time.dwHighDateTime;
        return static_cast<double>(value.QuadPart) / 10000.0;
    };
    return toMs(kernel) + toMs(user);
#else
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    const auto toMs = [](const timeval& time)
    {
        return static_cast<double>(time.tv_sec) * 1000.0 + static_cast<double>(time.tv_usec) / 1000.0;
    };
    return toMs(usage.ru_utime) + toMs(usage.ru_stime);
#endif
}

std::uint64_t peakRssBytes()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters));
    return static_cast<std::uint64_t>(counters.PeakWorkingSetSize);
#else
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
#if defined(__APPLE__)
    return static_cast<std::uint64_t>(usage.ru_maxrss);          // bytes
#else
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024U;  // kilobytes
#endif
#endif
}

// ---------------------------------------------------------------------------
// Platform metadata. OpenMP runtimes and schedulers differ across platforms,
// so a report records what actually ran instead of what the build requested.
// ---------------------------------------------------------------------------
QString compilerText()
{
#if defined(__clang__)
    return QStringLiteral("clang ") + QStringLiteral(__clang_version__).trimmed();
#elif defined(_MSC_VER)
    return QStringLiteral("msvc %1").arg(_MSC_FULL_VER);
#elif defined(__GNUC__)
    return QStringLiteral("gcc %1.%2.%3").arg(__GNUC__).arg(__GNUC_MINOR__).arg(__GNUC_PATCHLEVEL__);
#else
    return QStringLiteral("unknown");
#endif
}

/** Path of the loaded OpenMP runtime, e.g. vcomp140.dll or libomp.dylib. */
QString openMpLibraryPath()
{
    const void* const symbol = reinterpret_cast<const void*>(&omp_get_max_threads);
#if defined(_WIN32)
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(symbol), &module) != 0)
    {
        wchar_t path[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
        if (length > 0U)
        {
            return QString::fromWCharArray(path, static_cast<int>(length));
        }
    }
    // The address may resolve to this executable when the runtime is linked statically.
    for (const wchar_t* name : {L"vcomp140.dll", L"vcomp140d.dll", L"libomp140.x86_64.dll", L"libomp.dll"})
    {
        if (GetModuleHandleW(name) != nullptr)
        {
            return QString::fromWCharArray(name);
        }
    }
    return {};
#else
    Dl_info info{};
    if (dladdr(symbol, &info) != 0 && info.dli_fname != nullptr)
    {
        return QString::fromLocal8Bit(info.dli_fname);
    }
    return {};
#endif
}

QString cpuModelText()
{
#if defined(__APPLE__)
    char brand[256]{};
    std::size_t size = sizeof(brand);
    if (sysctlbyname("machdep.cpu.brand_string", brand, &size, nullptr, 0) == 0)
    {
        return QString::fromLatin1(brand).trimmed();
    }
    return {};
#elif defined(_WIN32)
    const QSettings processor(
        QStringLiteral("HKEY_LOCAL_MACHINE\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0"),
        QSettings::NativeFormat);
    return processor.value(QStringLiteral("ProcessorNameString")).toString().trimmed();
#else
    QFile cpuInfo(QStringLiteral("/proc/cpuinfo"));
    if (cpuInfo.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        while (!cpuInfo.atEnd())
        {
            const QString line = QString::fromLatin1(cpuInfo.readLine());
            if (line.startsWith(QStringLiteral("model name")))
            {
                return line.section(QLatin1Char(':'), 1).trimmed();
            }
        }
    }
    return {};
#endif
}

/**
 * Core classes, fastest first where the OS reports it. Hybrid CPUs matter
 * because a static OpenMP split waits for the slowest core's share.
 */
QJsonArray coreClasses()
{
    QJsonArray classes;
#if defined(__APPLE__)
    int levels = 0;
    std::size_t size = sizeof(levels);
    if (sysctlbyname("hw.nperflevels", &levels, &size, nullptr, 0) != 0)
    {
        return classes;
    }
    for (int level = 0; level < levels; ++level)
    {
        const QByteArray prefix = QByteArrayLiteral("hw.perflevel") + QByteArray::number(level);
        int logical = 0;
        int physical = 0;
        std::size_t intSize = sizeof(int);
        (void)sysctlbyname((prefix + ".logicalcpu").constData(), &logical, &intSize, nullptr, 0);
        intSize = sizeof(int);
        (void)sysctlbyname((prefix + ".physicalcpu").constData(), &physical, &intSize, nullptr, 0);
        char name[64]{};
        std::size_t nameSize = sizeof(name);
        (void)sysctlbyname((prefix + ".name").constData(), name, &nameSize, nullptr, 0);
        QJsonObject entry;
        entry[QStringLiteral("name")] = QString::fromLatin1(name);
        entry[QStringLiteral("cores")] = physical;
        entry[QStringLiteral("logical")] = logical;
        classes.append(entry);
    }
#elif defined(_WIN32)
    DWORD length = 0;
    (void)GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &length);
    if (length == 0U)
    {
        return classes;
    }
    std::vector<std::uint8_t> buffer(length);
    auto* const first = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data());
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, first, &length) == 0)
    {
        return classes;
    }
    // EfficiencyClass: a higher value is a faster core; one class means a uniform CPU.
    std::array<int, 256> cores{};
    std::array<int, 256> logical{};
    for (DWORD offset = 0; offset < length;)
    {
        const auto* const entry = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + offset);
        const BYTE efficiency = entry->Processor.EfficiencyClass;
        ++cores[efficiency];
        for (WORD group = 0; group < entry->Processor.GroupCount; ++group)
        {
            KAFFINITY mask = entry->Processor.GroupMask[group].Mask;
            while (mask != 0U)
            {
                logical[efficiency] += static_cast<int>(mask & 1U);
                mask >>= 1U;
            }
        }
        offset += entry->Size;
    }
    for (int efficiency = 255; efficiency >= 0; --efficiency)
    {
        if (cores[static_cast<std::size_t>(efficiency)] == 0)
        {
            continue;
        }
        QJsonObject entry;
        entry[QStringLiteral("efficiencyClass")] = efficiency;
        entry[QStringLiteral("cores")] = cores[static_cast<std::size_t>(efficiency)];
        entry[QStringLiteral("logical")] = logical[static_cast<std::size_t>(efficiency)];
        classes.append(entry);
    }
#endif
    return classes;
}

QJsonObject platformMetadata()
{
    QJsonObject platform;
    platform[QStringLiteral("compiler")] = compilerText();
#if defined(_OPENMP)
    platform[QStringLiteral("openmpSpec")] = static_cast<double>(_OPENMP);
#endif
    platform[QStringLiteral("openmpLibrary")] = QFileInfo(openMpLibraryPath()).fileName();
    platform[QStringLiteral("openmpLibraryPath")] = openMpLibraryPath();
    platform[QStringLiteral("ompDynamic")] = omp_get_dynamic() != 0;
    platform[QStringLiteral("cpuModel")] = cpuModelText();
    platform[QStringLiteral("coreClasses")] = coreClasses();
#if defined(__APPLE__)
    platform[QStringLiteral("threadQos")] = QStringLiteral("USER_INTERACTIVE");
#else
    platform[QStringLiteral("threadQos")] = QStringLiteral("default");
#endif
#if defined(_WIN32)
    SYSTEM_POWER_STATUS power{};
    if (GetSystemPowerStatus(&power) != 0 && power.ACLineStatus != 255U)
    {
        platform[QStringLiteral("acPower")] = power.ACLineStatus == 1U;
    }
#endif
    // Runtime tuning variables (OMP_WAIT_POLICY, KMP_BLOCKTIME, ...) change spin and wake behavior.
    QJsonObject environment;
    const QProcessEnvironment system = QProcessEnvironment::systemEnvironment();
    for (const QString& key : system.keys())
    {
        if (key.startsWith(QStringLiteral("OMP_")) || key.startsWith(QStringLiteral("KMP_"))
            || key.startsWith(QStringLiteral("GOMP_")))
        {
            environment[key] = system.value(key);
        }
    }
    platform[QStringLiteral("openmpEnvironment")] = environment;
    return platform;
}

// ---------------------------------------------------------------------------
// Deterministic data
// ---------------------------------------------------------------------------
class Lcg final
{
public:
    explicit Lcg(const std::uint64_t seed) : m_state(seed) {}
    std::uint32_t next()
    {
        m_state = m_state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>(m_state >> 33);
    }
    double unit() { return static_cast<double>(next()) / 2147483648.0; }

private:
    std::uint64_t m_state;
};

std::uint64_t fnv1a(const void* data, const std::size_t size, std::uint64_t hash = 1469598103934665603ULL)
{
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (std::size_t index = 0; index < size; ++index)
    {
        hash ^= bytes[index];
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::uint64_t hashImage(const QImage& image)
{
    std::uint64_t hash = fnv1a(nullptr, 0);
    const int width = image.width();
    const int height = image.height();
    hash = fnv1a(&width, sizeof(width), hash);
    hash = fnv1a(&height, sizeof(height), hash);
    const qsizetype rowBytes = static_cast<qsizetype>(image.width()) * image.depth() / 8;
    for (int y = 0; y < image.height(); ++y)
    {
        hash = fnv1a(image.constScanLine(y), static_cast<std::size_t>(rowBytes), hash);
    }
    return hash;
}

std::uint64_t hashNativeSurface(const GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry& geometry)
{
    std::uint64_t hash = fnv1a(nullptr, 0);
    const std::uint64_t points = geometry.xyz.size() / 3U;
    std::uint64_t cells = 0;
    if (geometry.topology)
    {
        std::visit([&cells](const auto& value) { cells = value.connectivity.size() / 3U; },
                   geometry.topology->cells);
    }
    hash = fnv1a(&points, sizeof(points), hash);
    hash = fnv1a(&cells, sizeof(cells), hash);
    hash = fnv1a(geometry.xyz.data(), geometry.xyz.size() * sizeof(float), hash);
    hash = fnv1a(geometry.heights.data(), geometry.heights.size() * sizeof(float), hash);
    if (geometry.topology)
    {
        std::visit([&hash](const auto& value) {
            if (!value.connectivity.empty()) {
                using Index = typename std::decay_t<decltype(value.connectivity)>::value_type;
                hash = fnv1a(value.connectivity.data(),
                             value.connectivity.size() * sizeof(Index), hash);
            }
        }, geometry.topology->cells);
    }
    return hash;
}

std::uint64_t hashDrawPayload(const ge::rhi::DrawPayload& payload)
{
    std::uint64_t hash = fnv1a(nullptr, 0);
    const std::uint64_t vertices = payload.vertices.size();
    const std::uint64_t indices = payload.indices.size();
    hash = fnv1a(&vertices, sizeof(vertices), hash);
    hash = fnv1a(&indices, sizeof(indices), hash);
    for (const auto& vertex : payload.vertices)
    {
        hash = fnv1a(vertex.position, sizeof(vertex.position), hash);
        hash = fnv1a(vertex.normal, sizeof(vertex.normal), hash);
        hash = fnv1a(vertex.color, sizeof(vertex.color), hash);
    }
    if (!payload.indices.empty())
        hash = fnv1a(payload.indices.data(), payload.indices.size() * sizeof(std::uint32_t), hash);
    return hash;
}

/**
 * Builds a deterministic organized range frame. `nanSeed` selects the invalid
 * pattern (topology); `phase` changes only Z values. About 5% of Z samples
 * are NaN; Intensity carries a 2% field mask. Confidence is included only for
 * frames of at most 4 MP to bound the 12 MP working set.
 */
RangeFrame makeRangeFrame(GraphicsFrameAssembler& builder, const int width, const int height,
                          const std::uint64_t nanSeed, const double phase)
{
    RangeFrame frame;
    frame.width = width;
    frame.height = height;
    frame.lengthUnit = GraphicsLengthUnit::Millimeter;
    frame.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    frame.xScale = 0.01;
    frame.yScale = 0.01;
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    const bool withConfidence = count <= 4'000'000U;
    auto zRes = builder.reserve<float>(count);
    auto iRes = builder.reserve<float>(count);
    auto mRes = builder.reserve<std::uint8_t>(count);
    if (!zRes || !iRes || !mRes) return {};
    GraphicsWriteRegion<float> zWrite = std::move(zRes).value();
    GraphicsWriteRegion<float> iWrite = std::move(iRes).value();
    GraphicsWriteRegion<std::uint8_t> mWrite = std::move(mRes).value();
    std::optional<GraphicsWriteRegion<float>> cWrite;
    if (withConfidence)
    {
        auto cRes = builder.reserve<float>(count);
        if (!cRes) return {};
        cWrite = std::move(cRes).value();
    }
    Lcg invalid(nanSeed);
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + x;
            const std::uint32_t roll = invalid.next() % 1000U;
            zWrite.data()[index] = roll < 50U
                ? std::numeric_limits<float>::quiet_NaN()
                : static_cast<float>(10.0 * std::sin(x * 0.01 + phase) + 5.0 * std::cos(y * 0.013));
            iWrite.data()[index] = static_cast<float>((x + y) % 4096);
            mWrite.data()[index] = (roll >= 50U && roll < 70U) ? 0U : 1U;
            if (cWrite)
            {
                cWrite->data()[index] = static_cast<float>(y) / static_cast<float>(height);
            }
        }
    }
    GraphicsRangeSamples samples(builder, "range", {}, width, height);
    samples.add(builder.seal(std::move(zWrite)), GraphicsChannelRole::CoordinateC, frame.z.samples);
    samples.add(builder.seal(std::move(iWrite)), GraphicsChannelRole::Intensity, frame.intensity.samples);
    samples.add(builder.seal(std::move(mWrite)), GraphicsChannelRole::Validity, frame.intensity.validity);
    if (cWrite)
    {
        samples.add(builder.seal(std::move(*cWrite)), GraphicsChannelRole::Confidence,
                    frame.confidence.samples);
    }
    return frame;
}

GraphicsFrame makeRangeFrameFixture(const int width, const int height, const std::uint64_t nanSeed,
                                    const double phase)
{
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    builder.addRange("range", makeRangeFrame(builder, width, height, nanSeed, phase), "Range");
    auto published = std::move(builder).publish();
    return published ? std::move(published).value() : GraphicsFrame{};
}

GraphicsImage makeImage(const GraphicsImagePixelFormat format, const int width, const int height, const std::uint64_t seed)
{
    const int stride = static_cast<int>(GraphicsImageValidation::minimumRowBytes(
        format, GraphicsImagePacking::Packed, width));
    const std::size_t size = static_cast<std::size_t>(stride) * static_cast<std::size_t>(height);
    const std::uint8_t bpp = GraphicsImageValidation::packedBitsPerPixel(format);
    const std::size_t alignment = bpp >= 32U ? alignof(std::uint32_t) : (bpp >= 16U ? alignof(std::uint16_t) : 1U);
    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
    auto regionRes = builder.reserve<std::uint8_t>(size, alignment);
    if (!regionRes) return {};
    GraphicsWriteRegion<std::uint8_t> region = std::move(regionRes).value();
    Lcg random(seed);
    // Smooth gradient plus noise keeps decoded images non-trivial but deterministic.
    for (int y = 0; y < height; ++y)
    {
        std::uint8_t* row = region.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride);
        for (int x = 0; x < stride; ++x)
        {
            row[x] = static_cast<std::uint8_t>(((x * 7) ^ (y * 3)) + (random.next() & 0x0FU));
        }
    }
    GraphicsImage image;
    image.pixels = builder.seal(std::move(region));
    image.width = width;
    image.height = height;
    image.stride = stride;
    image.pixelFormat = format;
    image.bitsPerPixel = bpp;
    return image;
}

bool waitForPresentation(ImageViewBackend& backend, const int timeoutMs = 10000)
{
    bool done = false;
    QEventLoop loop;
    backend.whenPresented([&done, &loop]()
    {
        done = true;
        loop.quit();
    });
    if (!done)
    {
        QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return done;
}

/** Waits until the engine's latest presentation, including derived builds, is rendered. */
bool waitForEnginePresentation(GraphicsViewer& engine, const int timeoutMs = 10000)
{
    // Shared state: a completion that arrives after a timeout must not touch this frame.
    const auto done = std::make_shared<bool>(false);
    QEventLoop loop;
    const QPointer<QEventLoop> guard(&loop);
    perf::whenActivePresented(engine, [done, guard]()
    {
        *done = true;
        if (guard != nullptr)
        {
            guard->quit();
        }
    });
    if (!*done)
    {
        QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return *done;
}

void pumpEvents(const int milliseconds)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
}

// ---------------------------------------------------------------------------
// Stage runner
// ---------------------------------------------------------------------------
struct Options
{
    QString filter;
    int runs = 3;
    int warmup = 5;
    int iterations = 60;
    int heavyIterations = 30;
    bool sceneDiagnostics = true;
};

struct Stage
{
    QString workload;
    QString name;
    bool heavy = false;
    /** Runs outside the measured region before iteration `i` (input preparation). */
    std::function<void(int)> prepare;
    /** The measured call for iteration `i`. */
    std::function<void(int)> body;
    /** Output hash after the last iteration; 0 when the stage has no comparable output. */
    std::function<std::uint64_t()> hash;
    QString note;
    /** True once the stage cannot produce valid samples; the run ends without a record. */
    std::function<bool()> stopped;
};

double percentile(std::vector<double> values, const double fraction)
{
    if (values.empty())
    {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const double position = fraction * static_cast<double>(values.size() - 1);
    const auto lower = static_cast<std::size_t>(std::floor(position));
    const auto upper = static_cast<std::size_t>(std::ceil(position));
    const double weight = position - static_cast<double>(lower);
    return values[lower] * (1.0 - weight) + values[upper] * weight;
}

class Runner final
{
public:
    explicit Runner(Options options) : m_options(std::move(options)) {}

    [[nodiscard]] bool selected(const QString& workload, const QString& name) const
    {
        const QString key = workload + QLatin1Char('/') + name;
        return m_options.filter.isEmpty() || key.contains(m_options.filter);
    }

    void run(const Stage& stage)
    {
        if (!selected(stage.workload, stage.name))
        {
            return;
        }
        const int iterations = stage.heavy ? m_options.heavyIterations : m_options.iterations;
        std::fprintf(stderr, "[perf] %s/%s x%d x%d runs\n",
                     qPrintable(stage.workload), qPrintable(stage.name), iterations, m_options.runs);
        QJsonArray runs;
        int sequence = 0;
        for (int warm = 0; warm < m_options.warmup; ++warm, ++sequence)
        {
            if (stage.prepare) stage.prepare(sequence);
            if (stage.stopped && stage.stopped()) return;
            stage.body(sequence);
            if (stage.stopped && stage.stopped()) return;
        }
        for (int run = 0; run < m_options.runs; ++run)
        {
            std::vector<double> wallMs;
            wallMs.reserve(static_cast<std::size_t>(iterations));
            std::uint64_t allocations = 0;
            std::uint64_t allocationBytes = 0;
            double cpuMs = 0.0;
            for (int iteration = 0; iteration < iterations; ++iteration, ++sequence)
            {
                if (stage.prepare) stage.prepare(sequence);
                if (stage.stopped && stage.stopped()) return;
                gAllocationCount.store(0);
                gAllocationBytes.store(0);
                const double cpuBefore = processCpuMs();
                gCountAllocations.store(true);
                const auto begin = std::chrono::steady_clock::now();
                stage.body(sequence);
                const auto end = std::chrono::steady_clock::now();
                gCountAllocations.store(false);
                cpuMs += processCpuMs() - cpuBefore;
                allocations += gAllocationCount.load();
                allocationBytes += gAllocationBytes.load();
                wallMs.push_back(std::chrono::duration<double, std::milli>(end - begin).count());
                if (stage.stopped && stage.stopped()) return;
            }
            double mean = 0.0;
            for (const double value : wallMs) mean += value;
            mean /= static_cast<double>(std::max<std::size_t>(1U, wallMs.size()));
            QJsonObject runObject;
            runObject[QStringLiteral("iterations")] = iterations;
            runObject[QStringLiteral("p50Ms")] = percentile(wallMs, 0.50);
            runObject[QStringLiteral("p95Ms")] = percentile(wallMs, 0.95);
            runObject[QStringLiteral("p99Ms")] = percentile(wallMs, 0.99);
            // The single worst iteration shows scheduler stalls that p95 hides.
            runObject[QStringLiteral("maxMs")] = wallMs.empty()
                ? 0.0
                : *std::max_element(wallMs.begin(), wallMs.end());
            runObject[QStringLiteral("meanMs")] = mean;
            runObject[QStringLiteral("cpuMsPerIteration")] = cpuMs / iterations;
            runObject[QStringLiteral("allocationsPerIteration")] =
                static_cast<double>(allocations) / iterations;
            runObject[QStringLiteral("allocatedBytesPerIteration")] =
                static_cast<double>(allocationBytes) / iterations;
            runs.append(runObject);
        }
        QJsonObject stageObject;
        stageObject[QStringLiteral("workload")] = stage.workload;
        stageObject[QStringLiteral("stage")] = stage.name;
        stageObject[QStringLiteral("runs")] = runs;
        const std::uint64_t outputHash = stage.hash ? stage.hash() : 0U;
        stageObject[QStringLiteral("outputHash")] =
            QStringLiteral("%1").arg(outputHash, 16, 16, QLatin1Char('0'));
        stageObject[QStringLiteral("peakRssBytes")] = static_cast<double>(peakRssBytes());
        if (!stage.note.isEmpty())
        {
            stageObject[QStringLiteral("note")] = stage.note;
        }
        m_stages.append(stageObject);
    }

    void addRecord(const QJsonObject& record) { m_stages.append(record); }
    void fail(const QString& message)
    {
        m_errors.append(message);
        std::fprintf(stderr, "[perf] %s\n", qPrintable(message));
    }
    [[nodiscard]] bool failed() const { return !m_errors.isEmpty(); }
    [[nodiscard]] int recordCount() const { return m_stages.size(); }
    [[nodiscard]] bool sceneDiagnostics() const { return m_options.sceneDiagnostics; }

    [[nodiscard]] QJsonObject report() const
    {
        QJsonObject meta;
        meta[QStringLiteral("gitDescribe")] = QStringLiteral(GRAPHICSENGINE_PERF_GIT_DESCRIBE);
        meta[QStringLiteral("buildType")] = QStringLiteral(GRAPHICSENGINE_PERF_BUILD_TYPE);
        meta[QStringLiteral("qt")] = QString::fromLatin1(qVersion());
        meta[QStringLiteral("os")] = QSysInfo::prettyProductName();
        meta[QStringLiteral("cpuArchitecture")] = QSysInfo::currentCpuArchitecture();
        meta[QStringLiteral("idealThreadCount")] = QThread::idealThreadCount();
        meta[QStringLiteral("ompMaxThreads")] = omp_get_max_threads();
        // Platform facts that change OpenMP behavior; compare_perf.py warns when they differ.
        meta[QStringLiteral("platform")] = platformMetadata();
        meta[QStringLiteral("qpaPlatform")] = QGuiApplication::platformName();
        meta[QStringLiteral("timestamp")] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        meta[QStringLiteral("runs")] = m_options.runs;
        meta[QStringLiteral("warmup")] = m_options.warmup;
        meta[QStringLiteral("iterations")] = m_options.iterations;
        meta[QStringLiteral("heavyIterations")] = m_options.heavyIterations;
        meta[QStringLiteral("allocationScope")] = QStringLiteral(
            "C++ operator new only; QImage/malloc excluded; Windows counts this executable only");
        QJsonObject root;
        root[QStringLiteral("schema")] = 1;
        root[QStringLiteral("meta")] = meta;
        root[QStringLiteral("stages")] = m_stages;
        root[QStringLiteral("errors")] = m_errors;
        return root;
    }

private:
    Options m_options;
    QJsonArray m_stages;
    QJsonArray m_errors;
};

// ---------------------------------------------------------------------------
// W1: organized range frames (GE-37, GE-43, GE-14)
// ---------------------------------------------------------------------------
void runRangeWorkload(Runner& runner, const QString& workload, const int width, const int height)
{
    const QStringList names = {
        QStringLiteral("range2d.convert"),
        QStringLiteral("surface.apply.stableTopology"),
        QStringLiteral("surface.apply.changingTopology"),
        QStringLiteral("engine.setFrame.range2d"),
        QStringLiteral("engine.setFrame.surface3d")};
    if (std::none_of(names.begin(), names.end(), [&](const QString& name) { return runner.selected(workload, name); }))
    {
        return;
    }
    const bool heavy = static_cast<qint64>(width) * height > 4'000'000;
    // A and B share the invalid pattern (stable topology); C changes it.
    const GraphicsFrame frameA = makeRangeFrameFixture(width, height, 11U, 0.0);
    const GraphicsFrame frameB = makeRangeFrameFixture(width, height, 11U, 0.7);
    const GraphicsFrame frameC = makeRangeFrameFixture(width, height, 23U, 0.3);
    const GraphicsRangeHandle handleA(frameA, frameA.ranges().front());
    const GraphicsRangeHandle handleB(frameB, frameB.ranges().front());
    const GraphicsRangeHandle handleC(frameC, frameC.ranges().front());

    {
        RangeFrameImageConverter converter;
        QImage displayed; // Retained like the displayed image, so buffer reuse is realistic.
        runner.run({workload, names[0], heavy, {},
                    [&](const int i) { displayed = converter.convert(i % 2 == 0 ? handleA : handleB, RangeFrameChannel::Range); },
                    [&]() { return hashImage(converter.convert(handleA, RangeFrameChannel::Range)); },
                    QStringLiteral("RangeFrameImageConverter::convert, Range channel, result retained between iterations")});
    }
    {
        using Native = GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry;
        std::shared_ptr<Native::Topology> topology;
        runner.run({workload, names[1], heavy, {},
                    [&](const int i) {
                        auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(
                            i % 2 == 0 ? handleA : handleB, topology);
                        if (prepared) topology = std::move(prepared->topology);
                    },
                    [&]() {
                        const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(handleA);
                        return prepared ? hashNativeSurface(*prepared) : 0U;
                    },
                    QStringLiteral("prepareRangeSurface, same invalid pattern; topology retained")});
    }
    {
        using Native = GraphicsRangeGeometry::detail::NativeRangeSurfaceGeometry;
        std::shared_ptr<Native::Topology> topology;
        runner.run({workload, names[2], heavy, {},
                    [&](const int i) {
                        auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(
                            i % 2 == 0 ? handleA : handleC, topology);
                        if (prepared) topology = std::move(prepared->topology);
                    },
                    [&]() {
                        const auto prepared = GraphicsRangeGeometry::detail::prepareRangeSurface(handleC);
                        return prepared ? hashNativeSurface(*prepared) : 0U;
                    },
                    QStringLiteral("prepareRangeSurface, alternating invalid pattern; topology rebuilt")});
    }
    const auto engineStage = [&](const QString& name, const GraphicsDisplayMode mode, const QString& note)
    {
        if (!runner.selected(workload, name))
        {
            return;
        }
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(1280, 800);
        engine.show();
        engine.setFrame(frameA);
        engine.setDisplayMode(mode);
        pumpEvents(50);
        GraphicsFrame next;
        runner.run({workload, name, heavy,
                    [&](const int i)
                    {
                        GraphicsFrameAssembler nextBuilder(GraphicsFrameContext::local());
                        nextBuilder.revise(i % 2 == 0 ? frameA : frameB);
                        next = std::move(nextBuilder).publish().value();
                    },
                    [&](const int) { engine.setFrame(std::move(next)); },
                    {},
                    note});
        pumpEvents(50);
    };
    engineStage(names[3], GraphicsDisplayMode::Range2D,
                QStringLiteral("GraphicsEngine::setFrame in Range2D; deferred 2D conversion is measured by range2d.convert"));
    engineStage(names[4], GraphicsDisplayMode::Surface3D,
                QStringLiteral("GraphicsEngine::setFrame in Surface3D; derived geometry and RHI redraw stay on the worker/event loop"));
}

// ---------------------------------------------------------------------------
// W2: range -> point cloud (GE-39, GE-43)
// ---------------------------------------------------------------------------
void runPointCloudWorkload(Runner& runner)
{
    const QString workload = QStringLiteral("W2.pointcloud.12mp");
    const QStringList names = {QStringLiteral("build"), QStringLiteral("apply"), QStringLiteral("engine.setFrame.pointcloud3d"),
                               QStringLiteral("engine.present.pointcloud3d")};
    if (std::none_of(names.begin(), names.end(), [&](const QString& name) { return runner.selected(workload, name); }))
    {
        return;
    }
    const GraphicsFrame frameA = makeRangeFrameFixture(4000, 3000, 11U, 0.0);
    const GraphicsFrame frameB = makeRangeFrameFixture(4000, 3000, 11U, 0.7);
    const GraphicsRangeHandle handleA(frameA, frameA.ranges().front());
    const GraphicsRangeHandle handleB(frameB, frameB.ranges().front());
    PointCloudData built;
    runner.run({workload, names[0], true, {},
                [&](const int i) {
                    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
                    built = RangeFrameGeometryBuilder::buildPointCloud(
                        builder, i % 2 == 0 ? handleA : handleB).value();
                },
                [&]()
                {
                    GraphicsFrameAssembler builder(GraphicsFrameContext::local());
                    const PointCloudData cloud = RangeFrameGeometryBuilder::buildPointCloud(builder, handleA).value();
                    return fnv1a(cloud.xyz.data(), cloud.xyz.size() * sizeof(float));
                },
                QStringLiteral("RangeFrameGeometryBuilder::buildPointCloud")});
    {
        GraphicsFrameAssembler builderA(GraphicsFrameContext::local());
        std::vector<std::size_t> rowsA;
        const PointCloudData cloudA = RangeFrameGeometryBuilder::buildPointCloud(
            builderA, handleA, true, &rowsA).value();
        GraphicsFrameAssembler builderB(GraphicsFrameContext::local());
        std::vector<std::size_t> rowsB;
        const PointCloudData cloudB = RangeFrameGeometryBuilder::buildPointCloud(
            builderB, handleB, true, &rowsB).value();
        const GraphicsRangeHandle sourceA = handleA;
        const GraphicsRangeHandle sourceB = handleB;
        PointCloudData next;
        GraphicsRangeHandle nextSource;
        std::vector<std::size_t> nextRows;
        std::optional<ge::rhi::DrawPayload> lastPayload;
        runner.run({workload, names[1], true,
                    [&](const int i) {
                        next = i % 2 == 0 ? cloudA : cloudB;
                        nextSource = i % 2 == 0 ? sourceA : sourceB;
                        nextRows = i % 2 == 0 ? rowsA : rowsB;
                    },
                    [&](const int) {
                        lastPayload = ge::rhi::makeDrawPayload(next,
                            ge::rhi::OrganizedSource{nextSource, std::move(nextRows), 1, {}, {}});
                    },
                    [&]() {
                        std::vector<std::size_t> rows = rowsA;
                        const auto payload = ge::rhi::makeDrawPayload(cloudA,
                            ge::rhi::OrganizedSource{sourceA, std::move(rows), 1, {}, {}});
                        return payload ? hashDrawPayload(*payload) : 0U;
                    },
                    QStringLiteral("ge::rhi::makeDrawPayload organized point cloud (worker packing, moved input)")});
    }
    if (runner.selected(workload, names[2]))
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(1280, 800);
        engine.show();
        engine.setFrame(frameA);
        engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        (void)waitForEnginePresentation(engine);
        GraphicsFrame next;
        bool timedOut = false;
        runner.run({workload, names[2], true,
                    [&](const int i)
                    {
                        // Untimed: let the previous build and render finish first.
                        // A timeout here would overlap the next measured call.
                        if (!waitForEnginePresentation(engine))
                        {
                            timedOut = true;
                            runner.fail(QStringLiteral("presentation timeout in %1/%2 before iteration %3; stage stopped")
                                            .arg(workload, names[2]).arg(i));
                            return;
                        }
                        GraphicsFrameAssembler nextBuilder(GraphicsFrameContext::local());
                        nextBuilder.revise(i % 2 == 0 ? frameA : frameB);
                        next = std::move(nextBuilder).publish().value();
                    },
                    [&](const int) { engine.setFrame(std::move(next)); },
                    {},
                    QStringLiteral("GraphicsEngine::setFrame in PointCloud3D: GUI-thread time only; the derived build runs on a worker (GE-39)"),
                    [&timedOut]() { return timedOut; }});
        (void)waitForEnginePresentation(engine);
    }
    if (runner.selected(workload, names[3]))
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(1280, 800);
        engine.show();
        engine.setFrame(frameA);
        engine.setDisplayMode(GraphicsDisplayMode::PointCloud3D);
        (void)waitForEnginePresentation(engine);
        GraphicsFrame next;
        bool timedOut = false;
        runner.run({workload, names[3], true,
                    [&](const int i)
                    {
                        GraphicsFrameAssembler nextBuilder(GraphicsFrameContext::local());
                        nextBuilder.revise(i % 2 == 0 ? frameA : frameB);
                        next = std::move(nextBuilder).publish().value();
                    },
                    [&](const int i)
                    {
                        engine.setFrame(std::move(next));
                        if (!waitForEnginePresentation(engine))
                        {
                            timedOut = true;
                            runner.fail(QStringLiteral("presentation timeout in %1/%2 iteration %3; stage stopped")
                                            .arg(workload, names[3]).arg(i));
                        }
                    },
                    {},
                    QStringLiteral("GraphicsEngine::setFrame in PointCloud3D until the derived cloud is presented; set a native RHI platform for an actual render"),
                    [&timedOut]() { return timedOut; }});
    }
}

// ---------------------------------------------------------------------------
// W3: 2D formats at 3840x2160 (GE-40, GE-42 cost)
// ---------------------------------------------------------------------------
struct FormatCase
{
    const char* name;
    GraphicsImagePixelFormat format;
};

constexpr FormatCase kFormats[] = {
    {"mono8", GraphicsImagePixelFormat::Mono8},
    {"mono12packed", GraphicsImagePixelFormat::Mono12},
    {"rgb24", GraphicsImagePixelFormat::RGB24},
    {"ycbcr422", GraphicsImagePixelFormat::YCbCr422_8},
    {"bayerrg12", GraphicsImagePixelFormat::BayerRG12},
    {"rgb48", GraphicsImagePixelFormat::RGB48},
};

enum class ViewMode
{
    Fit,
    Zoom100,
    Zoom200
};

void configureView(ImageViewBackend& backend, const ViewMode mode)
{
    if (mode == ViewMode::Fit)
    {
        backend.widget()->setFitMode(true);
        return;
    }
    backend.widget()->setFitMode(false);
    backend.widget()->setZoomFactor(mode == ViewMode::Zoom100 ? 1.0 : 2.0);
}

/** Two alternating frames so every iteration presents a changed image. */
struct ImagePair
{
    GraphicsImage a;
    GraphicsImage b;
};

ImagePair makeImagePair(const GraphicsImagePixelFormat format, const int width, const int height)
{
    return {makeImage(format, width, height, 3U), makeImage(format, width, height, 5U)};
}

struct ImageStageView
{
    QSize viewport{1280, 720};
    ViewMode mode = ViewMode::Fit;
    std::optional<ImageColorView> colorView;
};

/**
 * Presents `images` alternately until each frame is presented. `images` is
 * called only when the stage is selected, so a workload can build a large
 * input once and share it between stages. The first presentation timeout
 * fails the report once and ends the stage, so a stalled view does not wait
 * out every remaining iteration.
 */
void runImageStage(Runner& runner, const QString& workload, const QString& name,
                   const std::function<const ImagePair&()>& images, const bool heavy,
                   const ImageStageView& view, const QString& note)
{
    if (!runner.selected(workload, name))
    {
        return;
    }
    const ImagePair& pair = images();
    ImageViewBackend backend;
    backend.resize(view.viewport);
    backend.show();
    backend.setImage(pair.a);
    configureView(backend, view.mode);
    if (view.colorView.has_value())
    {
        backend.setColorView(*view.colorView);
    }
    (void)waitForPresentation(backend);
    // Native windows can be clamped to the screen; record the size measured.
    const QSize actual = backend.widget()->size();
    const QString measuredNote = note + QStringLiteral("; widget %1x%2").arg(actual.width()).arg(actual.height());
    bool timedOut = false;
    runner.run({workload, name, heavy, {},
                [&](const int i)
                {
                    backend.setImage(i % 2 == 0 ? pair.a : pair.b);
                    if (!waitForPresentation(backend))
                    {
                        timedOut = true;
                        runner.fail(QStringLiteral("presentation timeout in %1/%2 iteration %3; stage stopped")
                                        .arg(workload, name).arg(i));
                    }
                },
                [&]()
                {
                    backend.setImage(pair.a);
                    (void)waitForPresentation(backend);
                    return hashImage(backend.widget()->image());
                },
                measuredNote,
                [&timedOut]() { return timedOut; }});
}

void runImageStage(Runner& runner, const QString& workload, const QString& name,
                   const GraphicsImagePixelFormat format, const ViewMode mode, const QString& note,
                   const std::optional<ImageColorView> colorView = std::nullopt)
{
    std::optional<ImagePair> images;
    runImageStage(runner, workload, name,
                  [&]() -> const ImagePair&
                  {
                      if (!images) images = makeImagePair(format, 3840, 2160);
                      return *images;
                  },
                  false, {QSize(1280, 720), mode, colorView}, note);
}

void runImageWorkload(Runner& runner)
{
    const QString workload = QStringLiteral("W3.image.4k");
    for (const FormatCase& format : kFormats)
    {
        const QString base = QString::fromLatin1(format.name);
        runImageStage(runner, workload, base + QStringLiteral(".fit"), format.format, ViewMode::Fit,
                      QStringLiteral("ImageViewBackend::setImage in Fit until whenPresented"));
        runImageStage(runner, workload, base + QStringLiteral(".zoom100"), format.format, ViewMode::Zoom100,
                      QStringLiteral("ImageViewBackend::setImage at 100% until the native tile or direct frame is presented"));
        runImageStage(runner, workload, base + QStringLiteral(".zoom200"), format.format, ViewMode::Zoom200,
                      QStringLiteral("ImageViewBackend::setImage at 200% until the native tile or direct frame is presented"));
    }

    // Direct formats keep the full frame, so their display transforms run on
    // every pixel of every frame (GE-40).
    ImageColorView redOnly;
    redOnly.model = ColorLayerModel::RGB;
    redOnly.mask = 0x01U;
    const QString transformNote = QStringLiteral(
        "ImageViewBackend::setImage at 100%; full-frame ImageDisplayTransform on a direct format");
    runImageStage(runner, workload, QStringLiteral("mono16.window.zoom100"), GraphicsImagePixelFormat::Mono16,
                  ViewMode::Zoom100, transformNote + QStringLiteral(" (default MSB Mono window)"));
    runImageStage(runner, workload, QStringLiteral("rgb24.maskR.zoom100"), GraphicsImagePixelFormat::RGB24,
                  ViewMode::Zoom100, transformNote + QStringLiteral(" (R channel only)"), redOnly);
    runImageStage(runner, workload, QStringLiteral("bgr24.maskR.zoom100"), GraphicsImagePixelFormat::BGR24,
                  ViewMode::Zoom100, transformNote + QStringLiteral(" (R channel only)"), redOnly);
}

// ---------------------------------------------------------------------------
// W8: 127 MP BayerRG8 presentation cost (13376x9528, 127,446,528 B/frame)
// ---------------------------------------------------------------------------
constexpr int kLargeImageWidth = 13376;
constexpr int kLargeImageHeight = 9528;

void runLargeImageWorkload(Runner& runner)
{
    const QString workload = QStringLiteral("W8.image.127mp");
    const QString bayerSource = QStringLiteral(
        "13376x9528 BayerRG8, 127,446,528 B/frame; ImageViewBackend::setImage until presented");
    // Built on first use and shared by every selected stage of its format.
    std::optional<ImagePair> bayer;
    std::optional<ImagePair> mono;
    const auto bayerImages = [&]() -> const ImagePair&
    {
        if (!bayer) bayer = makeImagePair(GraphicsImagePixelFormat::BayerRG8, kLargeImageWidth, kLargeImageHeight);
        return *bayer;
    };
    const auto monoImages = [&]() -> const ImagePair&
    {
        if (!mono) mono = makeImagePair(GraphicsImagePixelFormat::Mono8, kLargeImageWidth, kLargeImageHeight);
        return *mono;
    };
    struct LargeStage
    {
        const char* name;
        QSize viewport;
        ViewMode mode;
        const char* view;
    };
    const LargeStage bayerStages[] = {
        {"bayerrg8.fit.1280x720", {1280, 720}, ViewMode::Fit, "Fit, 1280x720 viewport"},
        {"bayerrg8.fit.1920x1080", {1920, 1080}, ViewMode::Fit, "Fit, 1920x1080 viewport"},
        {"bayerrg8.fit.3840x2160", {3840, 2160}, ViewMode::Fit, "Fit, 3840x2160 viewport"},
        {"bayerrg8.fit.7680x4320", {7680, 4320}, ViewMode::Fit, "Fit, 7680x4320 viewport"},
        {"bayerrg8.zoom100.1280x720", {1280, 720}, ViewMode::Zoom100, "100% native tile, 1280x720 viewport"},
        {"bayerrg8.zoom100.3840x2160", {3840, 2160}, ViewMode::Zoom100, "100% native tile, 3840x2160 viewport"},
    };
    for (const LargeStage& stage : bayerStages)
    {
        runImageStage(runner, workload, QString::fromLatin1(stage.name), bayerImages, true,
                      {stage.viewport, stage.mode, std::nullopt},
                      bayerSource + QStringLiteral(" (%1)").arg(QString::fromLatin1(stage.view)));
    }
    runImageStage(runner, workload, QStringLiteral("mono8.fit.3840x2160"), monoImages, true,
                  {QSize(3840, 2160), ViewMode::Fit, std::nullopt},
                  QStringLiteral("Same 13376x9528 source dimensions with Mono8; isolates Bayer conversion from frame traversal (Fit, 3840x2160 viewport)"));
    // Release the shared inputs before the next workload.
    bayer.reset();
    mono.reset();
}

// ---------------------------------------------------------------------------
// W9: save latency, worker stages and GUI heartbeat for issue #428
// ---------------------------------------------------------------------------
/**
 * @brief GUI event-dispatch interval sampler.
 * @details A synchronous save blocks this timer; an accepted engine save does
 *          not. A long interval appears in `maxMs` and is compared with the
 *          save wall time.
 */
class EventLoopHeartbeat final
{
public:
    EventLoopHeartbeat()
    {
        m_timer.setInterval(5);
        m_timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&m_timer, &QTimer::timeout, [this] { recordInterval(); });
    }

    void start()
    {
        m_intervals.clear();
        m_last.start();
        m_running = true;
        m_timer.start();
    }

    void stop()
    {
        m_timer.stop();
        if (m_running)
        {
            recordInterval();
        }
        m_running = false;
    }

    [[nodiscard]] QJsonObject summary() const
    {
        std::vector<double> values(m_intervals.cbegin(), m_intervals.cend());
        QJsonObject result;
        result[QStringLiteral("samples")] = static_cast<int>(values.size());
        result[QStringLiteral("p50Ms")] = percentile(values, 0.50);
        result[QStringLiteral("p95Ms")] = percentile(values, 0.95);
        result[QStringLiteral("maxMs")] = values.empty()
            ? 0.0 : *std::max_element(values.cbegin(), values.cend());
        return result;
    }

private:
    void recordInterval()
    {
        if (!m_last.isValid())
        {
            m_last.start();
            return;
        }
        const qint64 nanoseconds = m_last.nsecsElapsed();
        m_last.restart();
        m_intervals.push_back(static_cast<double>(nanoseconds) / 1'000'000.0);
    }

    QTimer m_timer;
    QElapsedTimer m_last;
    QVector<double> m_intervals;
    bool m_running = false;
};

std::uint64_t hashFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return 0;
    }
    std::uint64_t hash = fnv1a(nullptr, 0);
    // Keep the 1 MiB read buffer off the Windows 1 MiB default stack.
    QByteArray buffer(1 << 20, '\0');
    for (;;)
    {
        const qint64 count = file.read(buffer.data(), static_cast<qint64>(buffer.size()));
        if (count <= 0)
        {
            break;
        }
        hash = fnv1a(buffer.constData(), static_cast<std::size_t>(count), hash);
    }
    return hash;
}

GraphicsDisplayOptions saveDisplayOptions(const GraphicsImagePixelFormat format)
{
    GraphicsDisplayOptions options;
    if (graphicsImageHasWideScalar(format))
    {
        options.imageScalarAutoRange = false;
        options.imageScalarMinimum = -50.0;
        options.imageScalarMaximum = 50.0;
    }
    else
    {
        options.imageScalarAutoRange = false;
        options.imageScalarMinimum = 16.0;
        options.imageScalarMaximum = 240.0;
    }
    return options;
}

enum class SaveSource
{
    Image,
    Range2D
};

struct SaveCase
{
    const char* name;
    SaveSource source = SaveSource::Image;
    GraphicsImagePixelFormat format;
    int width;
    int height;
    const char* extension;
    /** Uses the numeric image action instead of the toolbar Save action. */
    bool imageAction = false;
    /** Submits live frames from a worker while the save runs. */
    bool livePump = false;
    /** Pre-creates the destination and requires the save to replace it. */
    bool overwriteExisting = false;
    /** UTF-8 destination name; empty derives it from `name`. */
    const char* fileName = nullptr;
};

void runSaveWorkload(Runner& runner)
{
    const QString workload = QStringLiteral("W9.save");
    const SaveCase cases[] = {
        {"small.mono8.640x480.png.engine", SaveSource::Image,
         GraphicsImagePixelFormat::Mono8, 640, 480, "png", false},
        {"small.mono8.640x480.png.engine.unicode", SaveSource::Image,
         GraphicsImagePixelFormat::Mono8, 640, 480, "png", false, false, false,
         "저장-유니코드-경로.png"},
        {"small.mono8.640x480.png.engine.overwrite", SaveSource::Image,
         GraphicsImagePixelFormat::Mono8, 640, 480, "png", false, false, true},
        {"large.mono8.4096x4096.png.engine", SaveSource::Image,
         GraphicsImagePixelFormat::Mono8, 4096, 4096, "png", false},
        {"large.mono8.4096x4096.tiff.engine", SaveSource::Image,
         GraphicsImagePixelFormat::Mono8, 4096, 4096, "tiff", false},
        {"large.mono16.4096x4096.png.engine", SaveSource::Image,
         GraphicsImagePixelFormat::Mono16, 4096, 4096, "png", false},
        {"127mp.bayerrg8.png.engine", SaveSource::Image,
         GraphicsImagePixelFormat::BayerRG8, kLargeImageWidth, kLargeImageHeight, "png", false},
        {"127mp.bayerrg8.png.engine.live", SaveSource::Image,
         GraphicsImagePixelFormat::BayerRG8, kLargeImageWidth, kLargeImageHeight,
         "png", false, true},
        {"127mp.bayerrg8.png.image", SaveSource::Image,
         GraphicsImagePixelFormat::BayerRG8, kLargeImageWidth, kLargeImageHeight, "png", true},
        {"127mp.bayerrg8.tiff.engine", SaveSource::Image,
         GraphicsImagePixelFormat::BayerRG8, kLargeImageWidth, kLargeImageHeight, "tiff", false},
        {"127mp.bayerrg8.gfd.engine", SaveSource::Image,
         GraphicsImagePixelFormat::BayerRG8, kLargeImageWidth, kLargeImageHeight, "gfd", false},
        {"range12mp.png.engine", SaveSource::Range2D,
         GraphicsImagePixelFormat::Mono8, 4000, 3000, "png"},
        {"range12mp.vti.engine", SaveSource::Range2D,
         GraphicsImagePixelFormat::Mono8, 4000, 3000, "vti"},
        {"wide.mono32float.1024x1024.png.engine", SaveSource::Image,
         GraphicsImagePixelFormat::Mono32Float, 1024, 1024, "png", false},
        {"wide.mono32float.1024x1024.tiff.image", SaveSource::Image,
         GraphicsImagePixelFormat::Mono32Float, 1024, 1024, "tif", true},
    };

    QTemporaryDir saveDirectory;
    if (!saveDirectory.isValid())
    {
        runner.fail(QStringLiteral("W9 could not create a temporary save directory"));
        return;
    }

    QString savePath;
    QString saveExtension;
    QString failure;
    GraphicsEngineFileDialog::setPresenter({{}, [&](QWidget*, const QString&, const QString&,
                                                    const QString& filters, QString* selected) {
        if (selected)
        {
            for (const QString& entry : filters.split(QStringLiteral(";;")))
            {
                if (entry.contains(QStringLiteral("*.") + saveExtension))
                {
                    *selected = entry;
                    break;
                }
            }
        }
        return savePath;
    }});
    GraphicsEngineMessageBox::setPresenter({[](QWidget*, const QString&, const QString&) {},
        [&](QWidget*, const QString&, const QString& message, const QString&) { failure = message; }});
    const auto resetPresenters = qScopeGuard([] {
        GraphicsEngineFileDialog::setPresenter({});
        GraphicsEngineMessageBox::setPresenter({});
    });

    std::mutex reportsMutex;
    std::vector<GraphicsSaveProfiler::Report> reports;
    GraphicsSaveProfiler::setSink([&](const GraphicsSaveProfiler::Report& report)
    {
        const std::lock_guard lock(reportsMutex);
        reports.push_back(report);
    });
    const auto resetProfiler = qScopeGuard([] { GraphicsSaveProfiler::setSink({}); });

    std::optional<GraphicsImage> cachedImage;
    GraphicsImagePixelFormat cachedFormat = GraphicsImagePixelFormat::Unknown;
    QSize cachedSize;
    QString reference127mpPngHash;
    int sequence = 0;
    for (const SaveCase& saveCase : cases)
    {
        if (!runner.selected(workload, QString::fromLatin1(saveCase.name)))
        {
            continue;
        }
        const bool rangeSource = saveCase.source == SaveSource::Range2D;
        std::size_t sourceBytes = 0;
        GraphicsImage source;
        GraphicsFrame rangeFrame;
        if (rangeSource)
        {
            rangeFrame = makeRangeFrameFixture(saveCase.width, saveCase.height,
                                               31U + static_cast<std::uint64_t>(sequence), 0.0);
            const auto& range = rangeFrame.ranges().front().payload;
            sourceBytes = samplesOf(rangeFrame, range.z.samples).size()
                + samplesOf(rangeFrame, range.intensity.samples).size()
                + samplesOf(rangeFrame, range.intensity.validity).size()
                + (range.confidence ? samplesOf(rangeFrame, range.confidence.samples).size() : 0U);
        }
        else
        {
            if (!cachedImage || cachedFormat != saveCase.format
                || cachedSize != QSize(saveCase.width, saveCase.height))
            {
                cachedImage = makeImage(saveCase.format, saveCase.width, saveCase.height,
                                        17U + static_cast<std::uint64_t>(sequence));
                cachedFormat = saveCase.format;
                cachedSize = QSize(saveCase.width, saveCase.height);
            }
            source = *cachedImage;
            sourceBytes = source.pixels.size();
        }
        const GraphicsDisplayOptions options = saveDisplayOptions(saveCase.format);
        GraphicsViewer engine(GraphicsFrameContext::local());
        {
            if (rangeSource)
            {
                engine.setFrame(std::move(rangeFrame));
            }
            else
            {
                GraphicsFrameAssembler frameBuilder(GraphicsFrameContext::local());
                frameBuilder.addImage("image", source);
                engine.setFrame(std::move(frameBuilder).publish().value());
            }
            engine.setDisplayMode(rangeSource
                ? GraphicsDisplayMode::Range2D : GraphicsDisplayMode::Image2D);
            engine.setDisplayOptions(options);
            if (!waitForEnginePresentation(engine, 60000))
            {
                runner.fail(QStringLiteral("W9 presentation timeout in %1")
                                .arg(QString::fromLatin1(saveCase.name)));
                continue;
            }
        }

        saveExtension = QString::fromLatin1(saveCase.extension);
        const QString fileName = saveCase.fileName != nullptr
            ? QString::fromUtf8(saveCase.fileName)
            : QStringLiteral("save-%1.%2")
                  .arg(QString::fromLatin1(saveCase.name), saveExtension);
        savePath = saveDirectory.filePath(fileName);
        if (saveCase.overwriteExisting)
        {
            QFile existing(savePath);
            if (!existing.open(QIODevice::WriteOnly | QIODevice::Truncate))
            {
                runner.fail(QStringLiteral("W9 could not stage the existing file for %1")
                                .arg(QString::fromLatin1(saveCase.name)));
                continue;
            }
            existing.write("existing");
        }
        failure.clear();
        {
            const std::lock_guard lock(reportsMutex);
            reports.clear();
        }
        GraphicsImage liveImage;
        std::uint64_t livePresentedBefore = 0;
        std::uint64_t liveCoalescedBefore = 0;
        if (saveCase.livePump)
        {
            // A visible viewport is required for worker ingress; hidden frames
            // are intentionally skipped by the presentation contract.
            engine.resize(1280, 800);
            engine.show();
            pumpEvents(100);
            liveImage = makeImage(GraphicsImagePixelFormat::Mono8, 4096, 4096, 97U);
            const GraphicsPresentationStats stats = engine.presentationStats();
            livePresentedBefore = stats.presented;
            liveCoalescedBefore = stats.coalesced;
        }
        std::atomic<bool> liveStop{false};
        std::atomic<std::uint64_t> liveSubmitted{0};
        std::thread liveProducer;
        const auto stopLiveProducer = [&]()
        {
            liveStop.store(true, std::memory_order_release);
            if (liveProducer.joinable()) liveProducer.join();
        };
        const auto startLiveProducer = [&]()
        {
            if (!saveCase.livePump) return;
            liveProducer = std::thread([&]()
            {
                std::uint64_t liveSequence = 1;
                while (!liveStop.load(std::memory_order_acquire))
                {
                    GraphicsFrameAssembler liveBuilder(GraphicsFrameContext::local());
                    liveBuilder.addImage("live", liveImage);
                    ++liveSequence;
                    const GraphicsSubmitResult result =
                        engine.setFrame(std::move(liveBuilder).publish().value());
                    if (result.admitted())
                    {
                        liveSubmitted.fetch_add(1, std::memory_order_relaxed);
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            });
        };
        const quint64 peakBefore = peakRssBytes();
        EventLoopHeartbeat heartbeat;
        heartbeat.start();
        pumpEvents(100);
        gAllocationCount.store(0);
        gAllocationBytes.store(0);
        const double cpuBefore = processCpuMs();
        gCountAllocations.store(true);
        bool saveAccepted = false;
        bool saveCompleted = false;
        QEventLoop saveLoop;
        const QMetaObject::Connection startedConnection = QObject::connect(
            &engine, &GraphicsViewer::saveStarted, &saveLoop, [&]() { saveAccepted = true; });
        const QMetaObject::Connection finishedConnection = QObject::connect(
            &engine, &GraphicsViewer::saveFinished, &saveLoop,
            [&]() { saveCompleted = true; saveLoop.quit(); });
        QTimer saveTimeout;
        saveTimeout.setSingleShot(true);
        QObject::connect(&saveTimeout, &QTimer::timeout, &saveLoop, &QEventLoop::quit);
        saveTimeout.start(120000);
        QElapsedTimer saveTimer;
        saveTimer.start();
        if (saveCase.imageAction)
        {
            engine.saveCurrentImage();
        }
        else if (auto* chrome = engine.findChild<GraphicsEngineChrome*>())
        {
            // Use the real toolbar action path instead of the private member.
            chrome->saveImageRequested();
        }
        else
        {
            failure = QStringLiteral("GraphicsEngine chrome was not found.");
        }
        if (saveAccepted && !saveCompleted)
        {
            startLiveProducer();
            saveLoop.exec();
        }
        const double saveMs = static_cast<double>(saveTimer.nsecsElapsed()) / 1'000'000.0;
        stopLiveProducer();
        if (!saveAccepted && failure.isEmpty())
        {
            failure = QStringLiteral("W9 save was not accepted");
        }
        else if (!saveCompleted && failure.isEmpty())
        {
            failure = QStringLiteral("W9 save completion timeout");
        }
        QObject::disconnect(startedConnection);
        QObject::disconnect(finishedConnection);
        gCountAllocations.store(false);
        const double cpuMs = processCpuMs() - cpuBefore;
        const std::uint64_t allocations = gAllocationCount.load();
        const std::uint64_t allocatedBytes = gAllocationBytes.load();
        pumpEvents(100);
        heartbeat.stop();

        std::uint64_t livePresented = 0;
        std::uint64_t liveCoalesced = 0;
        if (saveCase.livePump)
        {
            const GraphicsPresentationStats stats = engine.presentationStats();
            livePresented = stats.presented - livePresentedBefore;
            liveCoalesced = stats.coalesced - liveCoalescedBefore;
        }

        std::vector<GraphicsSaveProfiler::Report> saveReports;
        {
            const std::lock_guard lock(reportsMutex);
            saveReports = reports;
        }

        const QFileInfo savedFile(savePath);
        const bool saved = failure.isEmpty() && savedFile.exists() && savedFile.size() > 0;
        const bool existingReplaced = !saveCase.overwriteExisting
            || (saved && savedFile.size() != qint64(8));
        if (!saved)
        {
            runner.fail(QStringLiteral("W9 save failed in %1: %2")
                .arg(QString::fromLatin1(saveCase.name),
                     failure.isEmpty() ? QStringLiteral("file missing or empty") : failure));
        }
        if (saveCase.overwriteExisting && !existingReplaced)
        {
            runner.fail(QStringLiteral("W9 overwrite did not replace the staged file in %1")
                            .arg(QString::fromLatin1(saveCase.name)));
        }
        if (saveCase.livePump && liveSubmitted.load() == 0)
        {
            runner.fail(QStringLiteral("W9 live pump submitted no frames in %1")
                            .arg(QString::fromLatin1(saveCase.name)));
        }

        QJsonObject transitions;
        transitions[QStringLiteral("iterations")] = 1;
        transitions[QStringLiteral("p50Ms")] = saveMs;
        transitions[QStringLiteral("p95Ms")] = saveMs;
        transitions[QStringLiteral("p99Ms")] = saveMs;
        transitions[QStringLiteral("maxMs")] = saveMs;
        transitions[QStringLiteral("meanMs")] = saveMs;
        transitions[QStringLiteral("cpuMsPerIteration")] = cpuMs;
        transitions[QStringLiteral("allocationsPerIteration")] = static_cast<double>(allocations);
        transitions[QStringLiteral("allocatedBytesPerIteration")] = static_cast<double>(allocatedBytes);
        QJsonArray runs;
        runs.append(transitions);

        QJsonObject stage;
        stage[QStringLiteral("workload")] = workload;
        stage[QStringLiteral("stage")] = QString::fromLatin1(saveCase.name);
        stage[QStringLiteral("runs")] = runs;
        const QString outputHash = QStringLiteral("%1").arg(
            hashFile(savePath), 16, 16, QLatin1Char('0'));
        const bool liveHashChecked =
            saveCase.livePump && !reference127mpPngHash.isEmpty();
        if (saveCase.livePump)
        {
            stage[QStringLiteral("liveHashChecked")] = liveHashChecked;
            if (!liveHashChecked)
            {
                stage[QStringLiteral("liveHashNote")] = QStringLiteral(
                    "The non-live 127 MP reference stage was not selected; "
                    "the snapshot hash check did not run.");
            }
            else if (outputHash != reference127mpPngHash)
            {
                runner.fail(QStringLiteral(
                    "W9 live save changed the accepted 127 MP output hash"));
            }
        }
        if (!saveCase.livePump
            && std::strcmp(saveCase.name, "127mp.bayerrg8.png.engine") == 0)
        {
            reference127mpPngHash = outputHash;
        }
        stage[QStringLiteral("outputHash")] = outputHash;
        stage[QStringLiteral("peakRssBytes")] = static_cast<double>(peakRssBytes());
        stage[QStringLiteral("peakRssBeforeBytes")] = static_cast<double>(peakBefore);
        stage[QStringLiteral("fileBytes")] = static_cast<double>(savedFile.size());
        stage[QStringLiteral("sourceBytes")] = static_cast<double>(sourceBytes);
        stage[QStringLiteral("saved")] = saved;
        stage[QStringLiteral("entryPoint")] = saveCase.imageAction
            ? QStringLiteral("GraphicsEngine::saveCurrentImage")
            : QStringLiteral("GraphicsEngine::saveCurrentData");
        stage[QStringLiteral("unicodeDestination")] = saveCase.fileName != nullptr;
        stage[QStringLiteral("overwroteExisting")] = saveCase.overwriteExisting;
        if (saveCase.overwriteExisting)
        {
            // The pre-created sentinel is eight bytes; any published PNG/TIFF
            // result proves the staged replacement, not an untouched file.
            stage[QStringLiteral("existingReplaced")] = existingReplaced;
        }
        const QString formatName = saveCase.source == SaveSource::Range2D
            ? QStringLiteral("Range2D")
            : (saveCase.format == GraphicsImagePixelFormat::BayerRG8
                ? QStringLiteral("BayerRG8")
                : (saveCase.format == GraphicsImagePixelFormat::Mono32Float
                    ? QStringLiteral("Mono32Float")
                    : (saveCase.format == GraphicsImagePixelFormat::Mono16
                        ? QStringLiteral("Mono16") : QStringLiteral("Mono8"))));
        stage[QStringLiteral("format")] = QStringLiteral("%1x%2 %3 -> %4")
            .arg(saveCase.width).arg(saveCase.height)
            .arg(formatName, saveExtension);
        if (saveCase.livePump)
        {
            stage[QStringLiteral("livePump")] = true;
            stage[QStringLiteral("liveFrame")] = QStringLiteral("4096x4096 Mono8");
            stage[QStringLiteral("liveFrameBytes")] = static_cast<double>(liveImage.pixels.size());
            stage[QStringLiteral("liveTargetHz")] = 10;
            stage[QStringLiteral("liveSubmitted")] =
                static_cast<double>(liveSubmitted.load());
            stage[QStringLiteral("livePresented")] = static_cast<double>(livePresented);
            stage[QStringLiteral("liveCoalesced")] = static_cast<double>(liveCoalesced);
            stage[QStringLiteral("liveAppliedFps")] = saveMs > 0.0
                ? static_cast<double>(livePresented) * 1000.0 / saveMs : 0.0;
            stage[QStringLiteral("liveNote")] = QStringLiteral(
                "A worker submits a shared 4096x4096 Mono8 frame every 100 ms while "
                "the 127 MP save runs. presented counts GUI applies, not physical "
                "paint or a camera producer.");
        }
        stage[QStringLiteral("heartbeat")] = heartbeat.summary();
        QJsonArray profiles;
        for (const auto& report : saveReports)
        {
            QJsonObject profile;
            profile[QStringLiteral("operation")] = report.operation;
            profile[QStringLiteral("destination")] = report.destination;
            profile[QStringLiteral("totalMs")] = report.totalMilliseconds;
            QJsonArray profileStages;
            for (const auto& reportStage : report.stages)
            {
                QJsonObject stageObject;
                stageObject[QStringLiteral("name")] = reportStage.name;
                stageObject[QStringLiteral("ms")] = reportStage.milliseconds;
                if (reportStage.bytes >= 0)
                {
                    stageObject[QStringLiteral("bytes")] = static_cast<double>(reportStage.bytes);
                }
                profileStages.append(stageObject);
            }
            profile[QStringLiteral("stages")] = profileStages;
            profiles.append(profile);
        }
        if (saveReports.empty())
        {
            QJsonObject profile;
            profile[QStringLiteral("error")] = QStringLiteral("no profiler report");
            stage[QStringLiteral("profile")] = profile;
        }
        else
        {
            stage[QStringLiteral("profile")] = profiles.last();
        }
        stage[QStringLiteral("profiles")] = profiles;
        stage[QStringLiteral("note")] = QStringLiteral(
            "Synthetic 127 MP BayerRG8, Mono8/Mono16, wide scalar and Range2D inputs "
            "on the offscreen Qt platform. Unicode and overwrite destinations are "
            "staged locally. The live stage admits a shared 4K frame from a worker "
            "while the save runs. Both save actions submit to GraphicsSaveCoordinator "
            "and return while a single worker renders, encodes and publishes. Profiler "
            "sessions are thread-local, so the request (dialog/submit) and worker "
            "(render/encode/write) reports are separate. The heartbeat is a 5 ms GUI "
            "timer spanning submission through completion notification. "
            "This is not physical-camera, native-display, or disk-throughput acceptance.");
        runner.addRecord(stage);
        ++sequence;
    }
}

// ---------------------------------------------------------------------------
// W4: concurrent OpenMP users (GE-41)
// ---------------------------------------------------------------------------
void runConcurrentWorkload(Runner& runner)
{
    const QString workload = QStringLiteral("W4.concurrent");
    const QString name = QStringLiteral("bayerrg12.zoom200.withBackgroundBuilds");
    if (!runner.selected(workload, name))
    {
        return;
    }
    const GraphicsFrame range = makeRangeFrameFixture(4000, 3000, 11U, 0.0);
    const GraphicsRangeHandle handle(range, range.ranges().front());
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> cloudBuilds{0};
    std::atomic<std::uint64_t> rangeConversions{0};
    std::thread cloudWorker([&]()
    {
        while (!stop.load())
        {
            GraphicsFrameAssembler builder(GraphicsFrameContext::local());
            const PointCloudData cloud = RangeFrameGeometryBuilder::buildPointCloud(builder, handle).value();
            (void)cloud;
            cloudBuilds.fetch_add(1);
        }
    });
    std::thread convertWorker([&]()
    {
        RangeFrameImageConverter converter;
        while (!stop.load())
        {
            const QImage image = converter.convert(handle, RangeFrameChannel::Range);
            (void)image;
            rangeConversions.fetch_add(1);
        }
    });
    QElapsedTimer elapsed;
    elapsed.start();
    runImageStage(runner, workload, name, GraphicsImagePixelFormat::BayerRG12, ViewMode::Zoom200,
                  QStringLiteral("Compare with W3.image.4k/bayerrg12.zoom200 and W2 build p50; background threads run 12 MP cloud builds and Range2D conversions. Allocation and CPU figures include the background threads."));
    const double seconds = static_cast<double>(elapsed.elapsed()) / 1000.0;
    stop.store(true);
    cloudWorker.join();
    convertWorker.join();
    QJsonObject record;
    record[QStringLiteral("workload")] = workload;
    record[QStringLiteral("stage")] = QStringLiteral("backgroundThroughput");
    record[QStringLiteral("cloudBuildsPerSecond")] = static_cast<double>(cloudBuilds.load()) / seconds;
    record[QStringLiteral("rangeConversionsPerSecond")] = static_cast<double>(rangeConversions.load()) / seconds;
    record[QStringLiteral("note")] = QStringLiteral("Background rates while the foreground stage ran; compare with isolated W2 build and W1 12 MP range2d.convert");
    runner.addRecord(record);
}

// ---------------------------------------------------------------------------
// W6: accepted source-cache replacement without presentation queue or paint timing.
void runSourceCacheWorkload(Runner& runner)
{
    const QString workload = QStringLiteral("W6.sourceCache");
    const QStringList names{QStringLiteral("preview.threeSources.2mp"), QStringLiteral("mixed.threeSources.2mp")};
    for (int kind = 0; kind < names.size(); ++kind)
    {
        if (!runner.selected(workload, names[kind])) continue;
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(1280, 800);
        engine.show();
        if (!engine.setSources({{0U, "s0", "S0"}, {1U, "s1", "S1"}, {2U, "s2", "S2"}})) continue;
        GraphicsFrameAssembler frameBuilder(GraphicsFrameContext::local());
        frameBuilder.addImage("image", makeImage(GraphicsImagePixelFormat::RGB24, 1920, 1080, 7U), "Image");
        if (kind == 1) frameBuilder.addRange("range", makeRangeFrame(frameBuilder, 1920, 1080, 11U, 0.0), "Range");
        const GraphicsFrame frame = std::move(frameBuilder).publish().value();
        for (int source = 0; source < 3; ++source)
        {
            GraphicsSubmitOptions seed;
            seed.source = engine.sourceBinding("s" + std::to_string(source));
            (void)engine.setFrame(frame, std::move(seed));
        }
        pumpEvents(50);
        runner.run({workload, names[kind], false, {},
                    [&](const int iteration) {
                        GraphicsSubmitOptions update;
                        update.source = engine.sourceBinding("s" + std::to_string(iteration % 3));
                        (void)engine.setFrame(frame, std::move(update));
                    },
                    [&]() {
                        const auto activeSnapshot = engine.activeSourceSnapshot();
                        if (!activeSnapshot) return std::uint64_t{0};
                        const auto& current = *activeSnapshot->root;
                        return kind == 0 ? fnv1a(current.images().front().payload.data(), current.images().front().payload.pixels.size())
                            : [&] {
                                const auto bytes = samplesOf(current, current.ranges().front().payload.z.samples);
                                return fnv1a(bytes.data(), bytes.size());
                            }();
                    },
                    QStringLiteral("GUI-thread source-cache replacement; three registered 2 MP sources; excludes deferred paint and input allocation.")});
        pumpEvents(50);
    }
}

// W7: scene lifecycle using the existing public CPU diagnostic contract.
void runSceneMemoryWorkload(Runner& runner, const int width, const int height)
{
    const QString workload = QStringLiteral("W7.sceneMemory.%1mp")
        .arg((static_cast<qint64>(width) * height) / 1'000'000);
    const QString stage = QStringLiteral("image-range-surface-cloud-replace-clear");
    if (!runner.selected(workload, stage)) return;

    GraphicsFrameAssembler fixtureBuilder(GraphicsFrameContext::local());
    fixtureBuilder.addImage("image", makeImage(GraphicsImagePixelFormat::RGB24, width, height, 17U), "Image");
    fixtureBuilder.addRange("range", makeRangeFrame(fixtureBuilder, width, height, 11U, 0.0), "Range");
    auto fixturePublished = std::move(fixtureBuilder).publish();
    if (!fixturePublished)
    {
        runner.fail(workload + QStringLiteral(": invalid fixture"));
        return;
    }
    GraphicsFrame fixture = std::move(fixturePublished).value();
    const std::uint64_t pixels = static_cast<std::uint64_t>(width) * height;
    const std::uint64_t expectedSourceBytes = pixels
        * (3U + sizeof(float) * (pixels <= 4'000'000U ? 3U : 2U) + 1U);
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(1280, 800);
    engine.show();
    engine.setDiagnosticsEnabled(runner.sceneDiagnostics());
    QElapsedTimer interval;
    interval.start();
    const double cpuStartMs = processCpuMs();
    QJsonArray checkpoints;
    std::uint64_t observedPeakBytes = 0;
    const auto checkpoint = [&](const QString& name, const std::uint64_t sourceBytes,
                                const bool expectDerived)
    {
        if (!waitForEnginePresentation(engine, 30000))
        {
            runner.fail(workload + QStringLiteral(": presentation timed out at ") + name);
            return false;
        }
        const QJsonObject snapshot = engine.diagnosticSnapshot();
        if (runner.sceneDiagnostics())
        {
            bool valid = true;
            const auto bytes = [&](const char* key)
            {
                bool ok = false;
                const auto result = snapshot[QLatin1String(key)].toString().toULongLong(&ok);
                valid = valid && ok;
                return result;
            };
            const auto source = bytes("sourcePayloadBytes");
            const auto derived = bytes("derivedExclusivePayloadBytes");
            const auto total = bytes("observedPayloadBytes");
            (void)bytes("reservedVectorCapacityBytes");
            if (!valid || source != sourceBytes || total != source + derived
                || (expectDerived && derived == 0U) || (sourceBytes == 0U && total != 0U))
            {
                runner.fail(workload + QStringLiteral(": CPU payload mismatch at ") + name);
                return false;
            }
            observedPeakBytes = (std::max)(observedPeakBytes, total);
        }
        else if (!snapshot.isEmpty())
        {
            runner.fail(workload + QStringLiteral(": disabled diagnostics returned a snapshot"));
            return false;
        }
        checkpoints.append(QJsonObject{{"name", name}, {"diagnostics", snapshot},
            {"completionMs", static_cast<double>(interval.nsecsElapsed()) / 1'000'000.0}});
        return true;
    };
    engine.setFrame(std::move(fixture));
    if (!checkpoint(QStringLiteral("image"), expectedSourceBytes, false)) return;
    const auto imageSnapshot = engine.activeSourceSnapshot();
    if (!imageSnapshot
        || !engine.setActiveFrameResource(GraphicsResourceKey{imageSnapshot->revision.source, "range"}))
    {
        runner.fail(workload + QStringLiteral(": could not select range"));
        return;
    }
    std::array<std::uint64_t, 6> geometry{};
    for (const auto mode : {GraphicsDisplayMode::Surface3D, GraphicsDisplayMode::PointCloud3D})
    {
        engine.setDisplayMode(mode);
        const bool surface = mode == GraphicsDisplayMode::Surface3D;
        if (engine.displayMode() != mode)
        {
            runner.fail(workload + QStringLiteral(": requested display mode was not selected"));
            return;
        }
        if (!checkpoint(surface ? QStringLiteral("surface") : QStringLiteral("pointCloud"),
                        expectedSourceBytes, true)) return;
        auto* widget = engine.findChild<ge::rhi::RhiViewerWidget*>();
        if (widget == nullptr || widget->stagedInspectionRevision() == 0
            || widget->hasTriangles() != surface)
        {
            runner.fail(workload + QStringLiteral(": missing derived RHI geometry"));
            return;
        }
        geometry[surface ? 0 : 2] = widget->stagedInspectionRevision();
        geometry[surface ? 1 : 3] = widget->hasTriangles() ? 1U : 0U;
    }
    GraphicsFrameAssembler replacementBuilder(GraphicsFrameContext::local());
    replacementBuilder.addRange("range", makeRangeFrame(replacementBuilder, 32, 24, 13U, 0.4), "Range");
    engine.setFrame(std::move(replacementBuilder).publish().value());
    if (!checkpoint(QStringLiteral("replacement"), 32U * 24U * (sizeof(float) * 3U + 1U), true)) return;
    auto* replacementWidget = engine.findChild<ge::rhi::RhiViewerWidget*>();
    if (replacementWidget == nullptr
        || replacementWidget->stagedInspectionRevision() <= geometry[2]
        || replacementWidget->hasTriangles())
    {
        runner.fail(workload + QStringLiteral(": replacement retained old geometry"));
        return;
    }
    geometry[4] = replacementWidget->stagedInspectionRevision();
    geometry[5] = replacementWidget->hasTriangles() ? 1U : 0U;
    engine.clearData();
    if (!checkpoint(QStringLiteral("clear"), 0U, false)) return;
    const auto clearedSnapshot = engine.activeSourceSnapshot();
    auto* clearedWidget = engine.findChild<ge::rhi::RhiViewerWidget*>();
    if (clearedSnapshot.has_value() || clearedWidget == nullptr
        || clearedWidget->stagedInspectionRevision() != 0
        || clearedWidget->hasTriangles())
    {
        runner.fail(workload + QStringLiteral(": clear retained frame resources"));
        return;
    }
    QJsonObject record{{"workload", workload}, {"stage", stage},
        {"diagnosticsEnabled", runner.sceneDiagnostics()}, {"checkpoints", checkpoints},
        {"independentSourcePayloadBytes", QString::number(expectedSourceBytes)},
        {"geometryWitness", QJsonObject{
            {"surfaceStagedRevision", QString::number(geometry[0])},
            {"surfaceHasTriangles", geometry[1] != 0},
            {"pointCloudStagedRevision", QString::number(geometry[2])},
            {"pointCloudHasTriangles", geometry[3] != 0},
            {"replacementStagedRevision", QString::number(geometry[4])},
            {"replacementHasTriangles", geometry[5] != 0}}},
        {"observedCheckpointPeakBytes", runner.sceneDiagnostics()
            ? QJsonValue(QString::number(observedPeakBytes)) : QJsonValue(QJsonValue::Null)},
        {"runStartToStopMs", static_cast<double>(interval.nsecsElapsed()) / 1'000'000.0},
        {"processCpuMs", processCpuMs() - cpuStartMs},
        {"processPeakRssBytes", static_cast<double>(peakRssBytes())},
        {"outputHash", QStringLiteral("%1").arg(fnv1a(geometry.data(), sizeof(geometry)), 16, 16, QLatin1Char('0'))},
        {"completionKind", QGuiApplication::platformName() == QStringLiteral("offscreen")
            ? QStringLiteral("offscreen-noGPU") : QStringLiteral("native-presentation-callback")},
        {"note", "One lifecycle sample per invocation; no latency distribution or performance acceptance. "
            "Uses public diagnosticSnapshot; sampled retained CPU spans and vector capacity exclude GPU/transient peaks. "
            "Process peak RSS is cumulative; outputHash covers the installed RHI revision and primitive kind, not point/cell counts."}};
    runner.addRecord(record);
}

// W5: three-source LatestOnly ingress (regression watch)
// ---------------------------------------------------------------------------
void runIngressWorkload(Runner& runner)
{
    const QString workload = QStringLiteral("W5.ingress");
    const QString name = QStringLiteral("latestOnly.threeSources.3s");
    if (!runner.selected(workload, name))
    {
        return;
    }
    GraphicsViewer engine(GraphicsFrameContext::local());
    engine.resize(1280, 800);
    engine.show();
    if (!engine.setSources({{0U, "s0", "S0"}, {1U, "s1", "S1"}, {2U, "s2", "S2"}}))
    {
        std::fprintf(stderr, "[perf] setSources failed\n");
        return;
    }
    const GraphicsImage images[] = {
        makeImage(GraphicsImagePixelFormat::RGB24, 1280, 720, 7U),
        makeImage(GraphicsImagePixelFormat::RGB24, 1280, 720, 9U)};
    std::atomic<std::uint64_t> perSource[3]{};
    std::atomic<bool> stop{false};
    engine.resetPresentationStats();
    // Bindings resolve on the GUI thread before the producer starts.
    const std::optional<GraphicsSourceBinding> bindings[3] = {
        engine.sourceBinding("s0"), engine.sourceBinding("s1"), engine.sourceBinding("s2")};
    std::thread producer([&]()
    {
        std::uint64_t sequence = 0;
        while (!stop.load())
        {
            for (int source = 0; source < 3; ++source)
            {
                ++sequence;
                GraphicsFrameAssembler frameBuilder(GraphicsFrameContext::local());
                frameBuilder.addImage("image", images[sequence % 2], "Image");
                GraphicsSubmitOptions submit;
                submit.source = bindings[source];
                submit.onOutcome = [&perSource, source](const GraphicsFrameEvent& event)
                {
                    if (event.outcome == GraphicsFrameOutcome::Applied) perSource[source].fetch_add(1);
                };
                (void)engine.setFrame(std::move(frameBuilder).publish().value(), std::move(submit));
            }
        }
    });
    QElapsedTimer elapsed;
    elapsed.start();
    pumpEvents(3000);
    stop.store(true);
    producer.join();
    pumpEvents(200);
    const double seconds = static_cast<double>(elapsed.elapsed()) / 1000.0;
    const GraphicsPresentationStats stats = engine.presentationStats();
    QJsonObject record;
    record[QStringLiteral("workload")] = workload;
    record[QStringLiteral("stage")] = name;
    record[QStringLiteral("inputPerSecond")] = static_cast<double>(stats.input) / seconds;
    record[QStringLiteral("presentedPerSecond")] = static_cast<double>(stats.presented) / seconds;
    record[QStringLiteral("coalescedRatio")] = stats.input == 0U
        ? 0.0 : static_cast<double>(stats.coalesced) / static_cast<double>(stats.input);
    QJsonArray sources;
    for (const auto& count : perSource)
    {
        sources.append(static_cast<double>(count.load()) / seconds);
    }
    record[QStringLiteral("appliedPerSecondBySource")] = sources;
    record[QStringLiteral("note")] = QStringLiteral(
        "Ingress throughput and fairness: 'presented' counts frames applied to the 2D source mailbox, not painted frames "
        "(the multi-source view paints at display cadence). Applied rates per source should be similar.");
    runner.addRecord(record);
}
}

int main(int argc, char* argv[])
{
#if defined(__APPLE__)
    // Ask for performance cores. Threads created later (OpenMP workers, the
    // tile pool, producers) inherit this QoS class from the creating thread.
    (void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
    {
        // Deterministic raster painting; set QT_QPA_PLATFORM to override.
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication application(argc, argv);

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("GraphicsEngine private performance workloads W1-W9"));
    parser.addHelpOption();
    const QCommandLineOption filterOption(QStringLiteral("filter"), QStringLiteral("Run stages whose workload/stage contains <text>."), QStringLiteral("text"));
    const QCommandLineOption runsOption(QStringLiteral("runs"), QStringLiteral("Measured runs per stage (default 3)."), QStringLiteral("n"), QStringLiteral("3"));
    const QCommandLineOption warmupOption(QStringLiteral("warmup"), QStringLiteral("Warm-up iterations per stage (default 5)."), QStringLiteral("n"), QStringLiteral("5"));
    const QCommandLineOption iterationsOption(QStringLiteral("iterations"), QStringLiteral("Measured iterations per run (default 60)."), QStringLiteral("n"), QStringLiteral("60"));
    const QCommandLineOption heavyOption(QStringLiteral("heavy-iterations"), QStringLiteral("Measured iterations for 12 MP and 127 MP stages (default 30)."), QStringLiteral("n"), QStringLiteral("30"));
    const QCommandLineOption outOption(QStringLiteral("out"), QStringLiteral("JSON report path."), QStringLiteral("path"));
    const QCommandLineOption sceneDiagnosticsOption(QStringLiteral("scene-diagnostics"),
        QStringLiteral("W7 public CPU diagnostics (on/off; default on)."), QStringLiteral("mode"), QStringLiteral("on"));
    parser.addOptions({filterOption, runsOption, warmupOption, iterationsOption, heavyOption, outOption,
                       sceneDiagnosticsOption});
    parser.process(application);

    Options options;
    options.filter = parser.value(filterOption);
    options.runs = std::max(1, parser.value(runsOption).toInt());
    options.warmup = std::max(0, parser.value(warmupOption).toInt());
    options.iterations = std::max(1, parser.value(iterationsOption).toInt());
    options.heavyIterations = std::max(1, parser.value(heavyOption).toInt());
    const QString sceneDiagnostics = parser.value(sceneDiagnosticsOption);
    if (sceneDiagnostics != QStringLiteral("on") && sceneDiagnostics != QStringLiteral("off"))
    {
        std::fprintf(stderr, "[perf] --scene-diagnostics must be on or off\n");
        return 2;
    }
    options.sceneDiagnostics = sceneDiagnostics == QStringLiteral("on");
    const QString outPath = parser.isSet(outOption)
        ? parser.value(outOption)
        : QStringLiteral("graphicsengine-perf-%1.json").arg(QStringLiteral(GRAPHICSENGINE_PERF_GIT_DESCRIBE));

    Runner runner(options);
    runRangeWorkload(runner, QStringLiteral("W1.range.2mp"), 1920, 1080);
    runRangeWorkload(runner, QStringLiteral("W1.range.12mp"), 4000, 3000);
    runPointCloudWorkload(runner);
    runImageWorkload(runner);
    runLargeImageWorkload(runner);
    runSaveWorkload(runner);
    runConcurrentWorkload(runner);
    runIngressWorkload(runner);
    runSourceCacheWorkload(runner);
    const int sceneRecordStart = runner.recordCount();
    runSceneMemoryWorkload(runner, 1920, 1080);
    runSceneMemoryWorkload(runner, 4000, 3000);
    const int expectedSceneRecords = static_cast<int>(runner.selected(QStringLiteral("W7.sceneMemory.2mp"),
        QStringLiteral("image-range-surface-cloud-replace-clear")))
        + static_cast<int>(runner.selected(QStringLiteral("W7.sceneMemory.12mp"),
        QStringLiteral("image-range-surface-cloud-replace-clear")));
    if ((options.filter.contains(QStringLiteral("W7")) && expectedSceneRecords == 0)
        || runner.recordCount() - sceneRecordStart != expectedSceneRecords)
        runner.fail(QStringLiteral("W7 selected lifecycle records were not completed"));

    QFile file(outPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        std::fprintf(stderr, "[perf] cannot write %s\n", qPrintable(outPath));
        return 2;
    }
    file.write(QJsonDocument(runner.report()).toJson(QJsonDocument::Indented));
    std::fprintf(stderr, "[perf] wrote %s\n", qPrintable(outPath));
    return runner.failed() ? 3 : 0;
}
