#include "GraphicsImageFixture.h"
#include "QtTestHangLimit.h"
#include "GraphicsResourceFixture.h"
#include "GraphicsStandardYcbcr422SourceFixture.h"
#include "GraphicsStandardMono1pSourceFixture.h"
#include "GraphicsStandardRgbAlignedSourceFixture.h"
#include "GraphicsStandardRgbPlanarSourceFixture.h"
#include "data/GraphicsCpuColorDecode.h"
#include "data/GraphicsCpuProcessing.h"
#include "engine/backends/ImageViewBackend.h"
#include "engine/backends/MultiSourceImageBackend.h"
#include "engine/backends/NativeImageConversion.h"
#include "engine/backends/NativeTileScheduler.h"
#include "engine/backends/ImageHoverSampler.h"
#include "engine/chrome/GraphicsEngineChrome.h"
#include "engine/GraphicsViewer.h"
#include "engine/GraphicsFrameInternals.h"
#include "graphics/ViewportOverlay.h"
#include "graphics/image/LineProfileOverlayController.h"
#include "graphics/image/ImageViewWidget.h"

#include <QAccessible>
#include <QApplication>
#include <QContextMenuEvent>
#include <QPointer>
#include <QFont>
#include <QFontMetrics>
#include <QGraphicsLineItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QImage>
#include <QLabel>
#include <QLayout>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QDir>
#include <limits>
#include <QtTest/QSignalSpy>
#include <QStatusBar>
#include <QTimer>
#include <QSemaphore>
#include <QScopeGuard>
#include "engine/GraphicsImageScalar.h"
#include <QWheelEvent>
#include <QRegularExpression>
#include <QToolBar>
#include <QtTest/QtTest>

#include <array>
#include <atomic>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <iterator>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <cstring>
#include <functional>

// Heap-allocation counter for the #867 P1 warm-path check below (same
// malloc-forwarding pattern as GraphicsEngineBackendZeroAllocTests): the
// replacement `operator new` counts only while the counter is armed, and only
// on the thread that armed it. The measured presentation path runs on the GUI
// thread; worker threads (tile rendering, conversion pools) still finishing
// earlier frames are tallied separately as diagnostics, never against it.
namespace
{
std::atomic<bool> gPresentCountNew{false};
std::atomic<std::size_t> gPresentNewCount{0};
std::atomic<std::size_t> gPresentOtherThreadNewCount{0};
thread_local bool tPresentCountingThread = false;

void notePresentAllocation() noexcept
{
    if (!gPresentCountNew.load(std::memory_order_relaxed)) return;
    if (tPresentCountingThread)
        gPresentNewCount.fetch_add(1U, std::memory_order_relaxed);
    else
        gPresentOtherThreadNewCount.fetch_add(1U, std::memory_order_relaxed);
}

void* presentAllocUnaligned(const std::size_t size) noexcept
{
    notePresentAllocation();
    return std::malloc(size == 0U ? 1U : size);
}

void* presentAllocAligned(const std::size_t size, const std::align_val_t alignment) noexcept
{
    notePresentAllocation();
    const std::size_t alignVal = static_cast<std::size_t>(alignment);
#ifdef _WIN32
    return _aligned_malloc(size == 0U ? 1U : size, alignVal < sizeof(void*) ? sizeof(void*) : alignVal);
#else
    const std::size_t effectiveAlign = alignVal < sizeof(void*) ? sizeof(void*) : alignVal;
    const std::size_t requested = size == 0U ? 1U : size;
    const std::size_t padded = ((requested + effectiveAlign - 1U) / effectiveAlign) * effectiveAlign;
    void* ptr = nullptr;
    if (posix_memalign(&ptr, effectiveAlign, padded) != 0) return nullptr;
    return ptr;
#endif
}

void presentFreeAligned(void* ptr) noexcept
{
#ifdef _WIN32
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

struct ExpectedDevicePixelRatio
{
    bool requested = false;
    double value = 0.0;
    QString error;
};

/** Opt-in expected widget DPR for direct scale runs; unset means no check. */
ExpectedDevicePixelRatio expectedDevicePixelRatio()
{
    constexpr const char* variable = "GRAPHICSENGINE_TEST_EXPECT_DPR";
    ExpectedDevicePixelRatio result;
    if (!qEnvironmentVariableIsSet(variable) || qEnvironmentVariable(variable).isEmpty())
        return result;
    bool ok = false;
    const double value = qEnvironmentVariable(variable).toDouble(&ok);
    if (!ok || value <= 0.0)
    {
        result.error = QStringLiteral("%1 must be a positive number (or unset); got \"%2\"")
                           .arg(QLatin1String(variable), qEnvironmentVariable(variable));
        return result;
    }
    result.requested = true;
    result.value = value;
    return result;
}

class ScopedPresentAllocationCounter final
{
public:
    ScopedPresentAllocationCounter() noexcept
    {
        gPresentNewCount.store(0U, std::memory_order_relaxed);
        gPresentOtherThreadNewCount.store(0U, std::memory_order_relaxed);
        tPresentCountingThread = true;
        gPresentCountNew.store(true, std::memory_order_release);
    }
    ~ScopedPresentAllocationCounter()
    {
        gPresentCountNew.store(false, std::memory_order_release);
        tPresentCountingThread = false;
    }
    /** `operator new` calls on the arming (measured) thread. */
    [[nodiscard]] std::size_t count() const noexcept
    {
        return gPresentNewCount.load(std::memory_order_acquire);
    }
    /** Diagnostic only: concurrent `operator new` calls on other threads. */
    [[nodiscard]] std::size_t otherThreadCount() const noexcept
    {
        return gPresentOtherThreadNewCount.load(std::memory_order_acquire);
    }

private:
    ScopedPresentAllocationCounter(const ScopedPresentAllocationCounter&) = delete;
    ScopedPresentAllocationCounter& operator=(const ScopedPresentAllocationCounter&) = delete;
};
} // namespace

void* operator new(const std::size_t size)
{
    if (void* ptr = presentAllocUnaligned(size)) return ptr;
    throw std::bad_alloc();
}

void* operator new[](const std::size_t size)
{
    return ::operator new(size);
}

void* operator new(const std::size_t size, const std::nothrow_t&) noexcept
{
    return presentAllocUnaligned(size);
}

void* operator new[](const std::size_t size, const std::nothrow_t&) noexcept
{
    return presentAllocUnaligned(size);
}

void* operator new(const std::size_t size, const std::align_val_t alignment)
{
    if (void* ptr = presentAllocAligned(size, alignment)) return ptr;
    throw std::bad_alloc();
}

void* operator new[](const std::size_t size, const std::align_val_t alignment)
{
    return ::operator new(size, alignment);
}

void* operator new(const std::size_t size, const std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    return presentAllocAligned(size, alignment);
}

void* operator new[](const std::size_t size, const std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    return presentAllocAligned(size, alignment);
}

void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete[](void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { std::free(ptr); }
void operator delete(void* ptr, const std::nothrow_t&) noexcept { std::free(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::align_val_t) noexcept { presentFreeAligned(ptr); }
void operator delete[](void* ptr, std::align_val_t) noexcept { presentFreeAligned(ptr); }
void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept { presentFreeAligned(ptr); }
void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept { presentFreeAligned(ptr); }
void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { presentFreeAligned(ptr); }
void operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { presentFreeAligned(ptr); }

namespace
{
template <typename T>
std::vector<T> makeSpan(std::vector<T> values)
{
    return values;
}

const float* rangeZData(const GraphicsRangeHandle& handle)
{
    return reinterpret_cast<const float*>(samplesOf(handle.frame(), handle->z.samples).data());
}

using Role = GraphicsChannelRole;
using Order = ImageSampleOrder;

constexpr GraphicsPixelFormat kRgbx32 = static_cast<GraphicsPixelFormat>(0xFFFF0001U);
constexpr GraphicsPixelFormat kRgbx10 = static_cast<GraphicsPixelFormat>(0xFFFF0002U);
constexpr GraphicsPixelFormat kRgbx12 = static_cast<GraphicsPixelFormat>(0xFFFF0003U);
constexpr GraphicsPixelFormat kRgbx14 = static_cast<GraphicsPixelFormat>(0xFFFF0004U);
constexpr GraphicsPixelFormat kBiColorRgbg8 = static_cast<GraphicsPixelFormat>(0xFFFF0005U);

SampleArrangement slotArrangement(const std::initializer_list<Role> roles, const unsigned bits,
                                 const unsigned slotBits = 0U, const bool highBits = false,
                                 const unsigned columns = 1U)
{
    SampleArrangement arrangement;
    arrangement.slotRoles.assign(roles.begin(), roles.end());
    arrangement.bits = bits;
    arrangement.slotBits = slotBits;
    arrangement.highBits = highBits;
    arrangement.columns = columns;
    return arrangement;
}

SampleArrangement mosaicArrangement(const Role mosaicRole, const unsigned bits, const unsigned slotBits,
                                    const bool highBits, const GraphicsMosaicPattern& pattern)
{
    SampleArrangement arrangement = slotArrangement({mosaicRole}, bits, slotBits, highBits);
    arrangement.mosaic = pattern;
    return arrangement;
}

GraphicsMosaicPattern bayerPattern(const int pattern)
{
    const Role r = Role::Red, g = Role::Green, b = Role::Blue;
    GraphicsMosaicPattern result;
    result.columns = result.rows = 2U;
    switch (pattern)
    {
    case 0: result.colors = {r, g, g, b}; break; // RGGB
    case 1: result.colors = {g, r, b, g}; break; // GRBG
    case 2: result.colors = {g, b, r, g}; break; // GBRG
    default: result.colors = {b, g, g, r}; break; // BGGR
    }
    return result;
}

struct PixelLayout
{
    GraphicsPixelFormat format = GraphicsPixelFormat::Unknown;
    std::optional<SampleArrangement> arrangement;
    int bits = 0;
    int count = 0;
    int storedBits = 0;
};

PixelLayout arrangedLayout(const SampleArrangement& arrangement, const int bits, const int count)
{
    PixelLayout layout;
    layout.arrangement = arrangement;
    layout.bits = bits;
    layout.count = count;
    const unsigned slot = arrangement.slotBits != 0U ? arrangement.slotBits : arrangement.bits;
    layout.storedBits = static_cast<int>(slot * arrangement.slotRoles.size() / arrangement.columns);
    return layout;
}

PixelLayout standardLayout(const GraphicsPixelFormat format, const int bits, const int count, const int storedBits)
{
    PixelLayout layout;
    layout.format = format;
    layout.bits = bits;
    layout.count = count;
    layout.storedBits = storedBits;
    return layout;
}

PixelLayout bayerLayout(const int pattern, const int bits, const Order order)
{
    const bool low = order == Order::LowBits;
    const bool high = order == Order::HighBits;
    const bool pairs = order == Order::PackedPairs;
    if (low || high || pairs)
    {
        if (pairs)
        {
            const int stored = 12;
            switch (pattern)
            {
            case 0: return standardLayout(bits == 10 ? GraphicsPixelFormat::BayerRG10Packed : GraphicsPixelFormat::BayerRG12Packed,
                                          bits, 1, stored);
            case 1: return standardLayout(bits == 10 ? GraphicsPixelFormat::BayerGR10Packed : GraphicsPixelFormat::BayerGR12Packed,
                                          bits, 1, stored);
            case 2: return standardLayout(bits == 10 ? GraphicsPixelFormat::BayerGB10Packed : GraphicsPixelFormat::BayerGB12Packed,
                                          bits, 1, stored);
            default: return standardLayout(bits == 10 ? GraphicsPixelFormat::BayerBG10Packed : GraphicsPixelFormat::BayerBG12Packed,
                                           bits, 1, stored);
            }
        }
        if (high)
            return arrangedLayout(mosaicArrangement(Role::Mosaic, static_cast<unsigned>(bits), 16U, true,
                                                    bayerPattern(pattern)), bits, 1);
        switch (pattern)
        {
        case 0: return standardLayout(bits == 10 ? GraphicsPixelFormat::BayerRG10
                                                  : bits == 12 ? GraphicsPixelFormat::BayerRG12 : GraphicsPixelFormat::BayerRG14,
                                      bits, 1, 16);
        case 1: return standardLayout(bits == 10 ? GraphicsPixelFormat::BayerGR10
                                                  : bits == 12 ? GraphicsPixelFormat::BayerGR12 : GraphicsPixelFormat::BayerGR14,
                                      bits, 1, 16);
        case 2: return standardLayout(bits == 10 ? GraphicsPixelFormat::BayerGB10
                                                  : bits == 12 ? GraphicsPixelFormat::BayerGB12 : GraphicsPixelFormat::BayerGB14,
                                      bits, 1, 16);
        default: return standardLayout(bits == 10 ? GraphicsPixelFormat::BayerBG10
                                                   : bits == 12 ? GraphicsPixelFormat::BayerBG12 : GraphicsPixelFormat::BayerBG14,
                                       bits, 1, 16);
        }
    }
    switch (pattern)
    {
    case 0: return standardLayout(bits == 8 ? GraphicsPixelFormat::BayerRG8
                                   : bits == 10 ? GraphicsPixelFormat::BayerRG10p
                                   : bits == 12 ? GraphicsPixelFormat::BayerRG12p
                                   : bits == 14 ? GraphicsPixelFormat::BayerRG14p : GraphicsPixelFormat::BayerRG16,
                               bits, 1, bits);
    case 1: return standardLayout(bits == 8 ? GraphicsPixelFormat::BayerGR8
                                   : bits == 10 ? GraphicsPixelFormat::BayerGR10p
                                   : bits == 12 ? GraphicsPixelFormat::BayerGR12p
                                   : bits == 14 ? GraphicsPixelFormat::BayerGR14p : GraphicsPixelFormat::BayerGR16,
                               bits, 1, bits);
    case 2: return standardLayout(bits == 8 ? GraphicsPixelFormat::BayerGB8
                                   : bits == 10 ? GraphicsPixelFormat::BayerGB10p
                                   : bits == 12 ? GraphicsPixelFormat::BayerGB12p
                                   : bits == 14 ? GraphicsPixelFormat::BayerGB14p : GraphicsPixelFormat::BayerGB16,
                               bits, 1, bits);
    default: return standardLayout(bits == 8 ? GraphicsPixelFormat::BayerBG8
                                    : bits == 10 ? GraphicsPixelFormat::BayerBG10p
                                    : bits == 12 ? GraphicsPixelFormat::BayerBG12p
                                    : bits == 14 ? GraphicsPixelFormat::BayerBG14p : GraphicsPixelFormat::BayerBG16,
                                bits, 1, bits);
    }
}

PixelLayout rgbGenericLayout(const int bits, const bool bgr, const bool alpha, const bool padding, const Order order)
{
    const std::initializer_list<Role> roles = alpha || padding
        ? (bgr ? std::initializer_list<Role>{Role::Blue, Role::Green, Role::Red, padding ? Role::Unknown : Role::Alpha}
               : std::initializer_list<Role>{Role::Red, Role::Green, Role::Blue, padding ? Role::Unknown : Role::Alpha})
        : (bgr ? std::initializer_list<Role>{Role::Blue, Role::Green, Role::Red}
               : std::initializer_list<Role>{Role::Red, Role::Green, Role::Blue});
    const int count = alpha || padding ? 4 : 3;
    if (padding || bits == 14 || (bits == 14 && order == Order::Packed))
    {
        if (padding && bits == 8 && order == Order::Packed)
            return arrangedLayout(slotArrangement(roles, 8), 8, count);
        if (bits == 14 && order == Order::Packed)
            return arrangedLayout(slotArrangement(roles, 14), 14, count);
    }
    if (padding)
    {
        const unsigned slotBits = order == Order::Packed ? 0U : 16U;
        return arrangedLayout(slotArrangement(roles, static_cast<unsigned>(bits), slotBits, order == Order::HighBits),
                              bits, count);
    }
    if (bits == 16)
        return standardLayout(alpha ? (bgr ? GraphicsPixelFormat::BGRa16 : GraphicsPixelFormat::RGBa16)
                                    : (bgr ? GraphicsPixelFormat::BGR16 : GraphicsPixelFormat::RGB16), 16, count, 48);
    if (order == Order::HighBits)
        return arrangedLayout(slotArrangement(roles, static_cast<unsigned>(bits), 16U, true), bits, count);
    if (bits == 14 && order == Order::Packed)
        return arrangedLayout(slotArrangement(roles, 14), 14, count);
    if (order == Order::LowBits)
    {
        if (bits == 10)
            return standardLayout(alpha ? (bgr ? GraphicsPixelFormat::BGRa10 : GraphicsPixelFormat::RGBa10)
                                        : (bgr ? GraphicsPixelFormat::BGR10 : GraphicsPixelFormat::RGB10), 10, count, 16 * count);
        if (bits == 12)
            return standardLayout(alpha ? (bgr ? GraphicsPixelFormat::BGRa12 : GraphicsPixelFormat::RGBa12)
                                        : (bgr ? GraphicsPixelFormat::BGR12 : GraphicsPixelFormat::RGB12), 12, count, 16 * count);
        return standardLayout(alpha ? (bgr ? GraphicsPixelFormat::BGRa14 : GraphicsPixelFormat::RGBa14)
                                    : (bgr ? GraphicsPixelFormat::BGR14 : GraphicsPixelFormat::RGB14), 14, count, 16 * count);
    }
    if (bits == 10)
        return standardLayout(alpha ? (bgr ? GraphicsPixelFormat::BGRa10p : GraphicsPixelFormat::RGBa10p)
                                    : (bgr ? GraphicsPixelFormat::BGR10p : GraphicsPixelFormat::RGB10p), 10, count, 10 * count);
    if (bits == 12)
        return standardLayout(alpha ? (bgr ? GraphicsPixelFormat::BGRa12p : GraphicsPixelFormat::RGBa12p)
                                    : (bgr ? GraphicsPixelFormat::BGR12p : GraphicsPixelFormat::RGB12p), 12, count, 12 * count);
    return arrangedLayout(slotArrangement(roles, 14), 14, count);
}

PixelLayout pixelLayout(const GraphicsPixelFormat format, const Order order = Order::Packed)
{
    if (format == kBiColorRgbg8)
        return arrangedLayout(slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Green}, 8, 0, false, 2), 8, 2);
    if (format == kRgbx32) return arrangedLayout(slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, 8), 8, 4);
    if (format == kRgbx10 || format == kRgbx12 || format == kRgbx14)
    {
        const unsigned bits = format == kRgbx10 ? 10U : format == kRgbx12 ? 12U : 14U;
        const unsigned slotBits = order == Order::Packed ? 0U : 16U;
        return arrangedLayout(slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, bits, slotBits,
                                              order == Order::HighBits), static_cast<int>(bits), 4);
    }
    if (format == GraphicsPixelFormat::Mono10 || format == GraphicsPixelFormat::Mono12 || format == GraphicsPixelFormat::Mono14)
    {
        const int bits = format == GraphicsPixelFormat::Mono10 ? 10 : format == GraphicsPixelFormat::Mono12 ? 12 : 14;
        if (order == Order::Packed)
            return standardLayout(bits == 10 ? GraphicsPixelFormat::Mono10p
                                              : bits == 12 ? GraphicsPixelFormat::Mono12p : GraphicsPixelFormat::Mono14p,
                                  bits, 1, bits);
        if (order == Order::LowBits)
            return standardLayout(format, bits, 1, 16);
        if (order == Order::HighBits)
            return arrangedLayout(slotArrangement({Role::Mono}, static_cast<unsigned>(bits), 16U, true), bits, 1);
        return standardLayout(bits == 10 ? GraphicsPixelFormat::Mono10Packed : GraphicsPixelFormat::Mono12Packed,
                              bits, 1, 12);
    }
    if (format == GraphicsPixelFormat::BayerRG10 || format == GraphicsPixelFormat::BayerRG12 || format == GraphicsPixelFormat::BayerRG14)
        return bayerLayout(0, format == GraphicsPixelFormat::BayerRG10 ? 10 : format == GraphicsPixelFormat::BayerRG12 ? 12 : 14, order);
    if (format == GraphicsPixelFormat::BayerGR10 || format == GraphicsPixelFormat::BayerGR12 || format == GraphicsPixelFormat::BayerGR14)
        return bayerLayout(1, format == GraphicsPixelFormat::BayerGR10 ? 10 : format == GraphicsPixelFormat::BayerGR12 ? 12 : 14, order);
    if (format == GraphicsPixelFormat::BayerGB10 || format == GraphicsPixelFormat::BayerGB12 || format == GraphicsPixelFormat::BayerGB14)
        return bayerLayout(2, format == GraphicsPixelFormat::BayerGB10 ? 10 : format == GraphicsPixelFormat::BayerGB12 ? 12 : 14, order);
    if (format == GraphicsPixelFormat::BayerBG10 || format == GraphicsPixelFormat::BayerBG12 || format == GraphicsPixelFormat::BayerBG14)
        return bayerLayout(3, format == GraphicsPixelFormat::BayerBG10 ? 10 : format == GraphicsPixelFormat::BayerBG12 ? 12 : 14, order);
    if (format == GraphicsPixelFormat::RGB10 || format == GraphicsPixelFormat::RGB12 || format == GraphicsPixelFormat::RGB14)
        return rgbGenericLayout(format == GraphicsPixelFormat::RGB10 ? 10 : format == GraphicsPixelFormat::RGB12 ? 12 : 14, false, false, false, order);
    if (format == GraphicsPixelFormat::BGR10 || format == GraphicsPixelFormat::BGR12 || format == GraphicsPixelFormat::BGR14)
        return rgbGenericLayout(format == GraphicsPixelFormat::BGR10 ? 10 : format == GraphicsPixelFormat::BGR12 ? 12 : 14, true, false, false, order);
    if (format == GraphicsPixelFormat::RGBa10 || format == GraphicsPixelFormat::RGBa12 || format == GraphicsPixelFormat::RGBa14)
        return rgbGenericLayout(format == GraphicsPixelFormat::RGBa10 ? 10 : format == GraphicsPixelFormat::RGBa12 ? 12 : 14, false, true, false, order);
    if (format == GraphicsPixelFormat::BGRa10 || format == GraphicsPixelFormat::BGRa12 || format == GraphicsPixelFormat::BGRa14)
        return rgbGenericLayout(format == GraphicsPixelFormat::BGRa10 ? 10 : format == GraphicsPixelFormat::BGRa12 ? 12 : 14, true, true, false, order);

    switch (format)
    {
    case GraphicsPixelFormat::Mono1p: return standardLayout(format, 1, 1, 1);
    case GraphicsPixelFormat::Mono8: return standardLayout(format, 8, 1, 8);
    case GraphicsPixelFormat::Mono16: return standardLayout(format, 16, 1, 16);
    case GraphicsPixelFormat::Mono32: return standardLayout(format, 32, 1, 32);
    case GraphicsPixelFormat::Mono32f: return standardLayout(format, 32, 1, 32);
    case GraphicsPixelFormat::Data32s: return standardLayout(format, 32, 1, 32);
    case GraphicsPixelFormat::Mono10p: return standardLayout(format, 10, 1, 10);
    case GraphicsPixelFormat::Mono12p: return standardLayout(format, 12, 1, 12);
    case GraphicsPixelFormat::Mono14p: return standardLayout(format, 14, 1, 14);
    case GraphicsPixelFormat::RGB8: return standardLayout(format, 8, 3, 24);
    case GraphicsPixelFormat::BGR8: return standardLayout(format, 8, 3, 24);
    case GraphicsPixelFormat::RGB16: return standardLayout(format, 16, 3, 48);
    case GraphicsPixelFormat::BGR16: return standardLayout(format, 16, 3, 48);
    case GraphicsPixelFormat::RGBa8: return standardLayout(format, 8, 4, 32);
    case GraphicsPixelFormat::BGRa8: return standardLayout(format, 8, 4, 32);
    case GraphicsPixelFormat::RGBa16: return standardLayout(format, 16, 4, 64);
    case GraphicsPixelFormat::BGRa16: return standardLayout(format, 16, 4, 64);
    case GraphicsPixelFormat::RGB10p: return standardLayout(format, 10, 3, 30);
    case GraphicsPixelFormat::BGR10p: return standardLayout(format, 10, 3, 30);
    case GraphicsPixelFormat::RGB12p: return standardLayout(format, 12, 3, 36);
    case GraphicsPixelFormat::BGR12p: return standardLayout(format, 12, 3, 36);
    case GraphicsPixelFormat::RGBa10p: return standardLayout(format, 10, 4, 40);
    case GraphicsPixelFormat::BGRa10p: return standardLayout(format, 10, 4, 40);
    case GraphicsPixelFormat::RGBa12p: return standardLayout(format, 12, 4, 48);
    case GraphicsPixelFormat::BGRa12p: return standardLayout(format, 12, 4, 48);
    case GraphicsPixelFormat::YCbCr422_8: return standardLayout(format, 8, 2, 16);
    case GraphicsPixelFormat::YCbCr422_8_CbYCrY: return standardLayout(format, 8, 2, 16);
    case GraphicsPixelFormat::BiColorRGBG8: return standardLayout(format, 8, 2, 16);
    case GraphicsPixelFormat::BiColorBGRG8: return standardLayout(format, 8, 2, 16);
    case GraphicsPixelFormat::BayerRG8: return bayerLayout(0, 8, Order::Packed);
    case GraphicsPixelFormat::BayerGR8: return bayerLayout(1, 8, Order::Packed);
    case GraphicsPixelFormat::BayerGB8: return bayerLayout(2, 8, Order::Packed);
    case GraphicsPixelFormat::BayerBG8: return bayerLayout(3, 8, Order::Packed);
    case GraphicsPixelFormat::BayerRG16: return bayerLayout(0, 16, Order::Packed);
    case GraphicsPixelFormat::BayerGR16: return bayerLayout(1, 16, Order::Packed);
    case GraphicsPixelFormat::BayerGB16: return bayerLayout(2, 16, Order::Packed);
    case GraphicsPixelFormat::BayerBG16: return bayerLayout(3, 16, Order::Packed);
    case GraphicsPixelFormat::Mono10:
    case GraphicsPixelFormat::Mono12:
    case GraphicsPixelFormat::Mono14:
        break;
    default: break;
    }
    return standardLayout(format, 8, 3, 24);
}

int rowBytesFor(const PixelLayout& layout, const int width)
{
    if (layout.format != GraphicsPixelFormat::Unknown)
    {
        graphics_frame_detail::StandardImagePlan plan;
        if (graphics_frame_detail::planStandardImage(layout.format, width, 1, 0, plan) == nullptr && plan.described)
            return static_cast<int>(plan.rowBytes);
    }
    if (layout.arrangement)
    {
        const auto& arrangement = *layout.arrangement;
        const std::uint64_t slot = arrangement.slotBits != 0U ? arrangement.slotBits : arrangement.bits;
        const std::uint64_t groupBits = slot * arrangement.slotRoles.size();
        return static_cast<int>((static_cast<std::uint64_t>(width) * groupBits / arrangement.columns + 7U) / 8U);
    }
    return 0;
}

struct AlphaCase
{
    const char* name;
    PixelLayout layout;
    bool alpha;
};

const std::vector<AlphaCase>& alphaCases()
{
    static const std::vector<AlphaCase> cases = {
        {"RGBa8", pixelLayout(GraphicsPixelFormat::RGBa8), true},
        {"BGRa8", pixelLayout(GraphicsPixelFormat::BGRa8), true},
        {"RGBa10p", pixelLayout(GraphicsPixelFormat::RGBa10p), true},
        {"BGRa10p", pixelLayout(GraphicsPixelFormat::BGRa10p), true},
        {"RGBa12p", pixelLayout(GraphicsPixelFormat::RGBa12p), true},
        {"BGRa12p", pixelLayout(GraphicsPixelFormat::BGRa12p), true},
        {"RGBa16", pixelLayout(GraphicsPixelFormat::RGBa16), true},
        {"BGRa16", pixelLayout(GraphicsPixelFormat::BGRa16), true},
        {"RGBa14 packed", arrangedLayout(slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Alpha}, 14), 14, 4), true},
        {"BGRa14 packed", arrangedLayout(slotArrangement({Role::Blue, Role::Green, Role::Red, Role::Alpha}, 14), 14, 4), true},
        {"RGBX8", pixelLayout(kRgbx32), false},
        {"RGBX10 packed", arrangedLayout(slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, 10), 10, 4), false},
        {"RGBX12 packed", arrangedLayout(slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, 12), 12, 4), false},
        {"RGBX14 packed", arrangedLayout(slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, 14), 14, 4), false},
        {"RGBX16", arrangedLayout(slotArrangement({Role::Red, Role::Green, Role::Blue, Role::Unknown}, 16, 16), 16, 4), false},
    };
    return cases;
}

ImageSamples floatScalarSource(const std::vector<float>& values, const int width, const int height)
{
    ImageSamples image;
    image.width = width;
    image.height = height;
    image.stride = width * sizeof(float);
    image.format = GraphicsPixelFormat::Mono32f;
    image.bytes = bytesOf(values);
    return image;
}

template <typename Writer>
ImageSamples buildNativeImage(
    const GraphicsPixelFormat format,
    const int width,
    const int height,
    const int stride,
    Writer&& writer,
    const Order alignment = Order::Packed)
{
    const PixelLayout layout = pixelLayout(format, alignment);
    const std::size_t size = static_cast<std::size_t>(stride) * static_cast<std::size_t>(height);
    ImageSamples image;
    image.width = width;
    image.height = height;
    image.format = layout.format;
    image.arrangement = layout.arrangement;
    image.stride = stride;
    image.bytes.assign(size, 0U);
    writer(image.bytes.data());
    return image;
}

ImageSamples makeNativeImage(
    const GraphicsPixelFormat format,
    const int width,
    const int height,
    const Order packing = Order::Packed)
{
    const PixelLayout layout = pixelLayout(format, packing);
    const int stride = rowBytesFor(layout, width);
    return buildNativeImage(format, width, height, stride, [](std::uint8_t*) {}, packing);
}

ImageSamples makeBayerImage(const int width, const int height)
{
    return makeNativeImage(GraphicsPixelFormat::BayerRG8, width, height);
}

ImageSamples makeSolidRgba32(
    const int width,
    const int height,
    const std::uint8_t red,
    const std::uint8_t green,
    const std::uint8_t blue,
    const GraphicsPixelFormat format = GraphicsPixelFormat::RGBa8)
{
    return buildNativeImage(
        format, width, height, width * 4,
        [width, height, red, green, blue](std::uint8_t* pixels)
        {
            for (int y = 0; y < height; ++y)
            {
                auto* row = pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4U;
                for (int x = 0; x < width; ++x)
                {
                    auto* pixel = row + static_cast<std::size_t>(x) * 4U;
                    pixel[0] = red;
                    pixel[1] = green;
                    pixel[2] = blue;
                    pixel[3] = 255U;
                }
            }
        });
}

template <typename Value>
void fillBayerRg8(ImageSamples& image, Value value)
{
    for (int y = 0; y < image.height; ++y)
    {
        for (int x = 0; x < image.width; ++x)
        {
            image.bytes[static_cast<std::size_t>(y) * static_cast<std::size_t>(image.stride) + static_cast<std::size_t>(x)] =
                static_cast<std::uint8_t>(value(x, y));
        }
    }
}

void prepareManualZoomView(ImageViewBackend& backend)
{
    backend.resize(160, 120);
    backend.show();
    backend.widget()->setFitMode(false);
    backend.widget()->setZoomFactor(1.0);
}

QImage makeTile(const QSize size)
{
    QImage image(size, QImage::Format_RGB888);
    image.fill(Qt::black);
    return image;
}

void sendMouseMove(QWidget* target, const QPoint& local)
{
    QMouseEvent event(
        QEvent::MouseMove,
        QPointF(local),
        target->mapToGlobal(local),
        Qt::NoButton,
        Qt::NoButton,
        Qt::NoModifier);
    QCoreApplication::sendEvent(target, &event);
}

QPointer<QMenu> waitForContextPopup()
{
    QPointer<QMenu> menu;
    if (!QTest::qWaitFor([&] {
            menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            return menu && menu->isVisible();
        }, graphics_test::hangLimitMs))
        return {};
    return menu;
}

bool waitForPopupDismissal(const QPointer<QMenu>& menu)
{
    return QTest::qWaitFor([&] { return !menu || !menu->isVisible(); },
                           graphics_test::hangLimitMs);
}

bool selectOpenContextAction(const QPointer<QMenu>& menu, const QString& text)
{
    if (!menu) return false;
    for (QAction* const action : menu->actions())
    {
        if (action->text() == text)
        {
            QSignalSpy triggered(action, &QAction::triggered);
            menu->setActiveAction(action);
            QTest::keyClick(menu.data(), Qt::Key_Return);
            return QTest::qWaitFor([&] {
                return triggered.size() == 1 && (!menu || !menu->isVisible());
            }, graphics_test::hangLimitMs);
        }
    }
    menu->close();
    return false;
}

bool selectContextAction(LineProfileOverlayController& controller,
                         QGraphicsView& view,
                         const QString& text,
                         const QPointF& scenePosition = QPointF(1.0, 1.0),
                         std::function<void()> beforeSelection = {})
{
    controller.showContextMenu(scenePosition, view.mapToGlobal(QPoint(10, 10)));
    const auto menu = waitForContextPopup();
    if (!menu) return false;
    if (beforeSelection) beforeSelection();
    return selectOpenContextAction(menu, text);
}

}

class ImageViewBackendRoiTests final : public QObject
{
    Q_OBJECT

private slots:
    void adaptiveRenderingPolicyChecksCostsAndBudgets()
    {
        using namespace ImageRenderingPolicy;
        Work work;
        work.sourceSize = QSize(1024, 1024);
        work.directView = true;
        work.tileSupported = true;
        QCOMPARE(choose(work), Path::DirectView);
        work.fit = true;
        work.fitDownsamples = true;
        QCOMPARE(choose(work), Path::FitSampling);
        work.fitDownsamples = false;
        work.directView = false;
        QCOMPARE(choose(work), Path::FullFrame);
        work.fit = false;
        work.tileSupported = false;
        QCOMPARE(choose(work), Path::FullFrame);
        work.tileSupported = true;
        work.tileSize = QSize(960, 720);
        QCOMPARE(choose(work), Path::NativeTile); // Unmeasured format.
        work.profile = &kBayer8;
        QCOMPARE(choose(work), Path::FullFrame);

        work.tileSize = QSize(820, 720);
        QCOMPARE(choose(work), Path::NativeTile);
        work.retainingFullFrame = true;
        QCOMPARE(choose(work), Path::FullFrame);
        work.tileSize = QSize(640, 480);
        QCOMPARE(choose(work), Path::NativeTile);
        work.tileSize = QSize();
        QCOMPARE(choose(work), Path::NativeTile);
        work.tileSize = QSize(1026, 720);
        QCOMPARE(choose(work), Path::NativeTile);

        work.sourceSize = QSize(1800, 1800); // Within the GUI budget.
        work.tileSize = QSize(1440, 900);
        QCOMPARE(choose(work), Path::FullFrame);
        work.sourceSize = QSize(2048, 2048); // Fits the byte budget, exceeds the GUI budget.
        work.tileSize = QSize(1440, 900);
        QCOMPARE(choose(work), Path::NativeTile);
        work.profile = &kMono12Packed;
        work.sourceSize = QSize(1024, 1024);
        work.tileSize = QSize(1024, 900);
        QCOMPARE(choose(work), Path::FullFrame);
        work.sourceSize = QSize(1600, 1600); // Exceeds the GUI budget.
        work.tileSize = QSize(1440, 900);
        QCOMPARE(choose(work), Path::NativeTile);

        // The 24 MiB conversion-storage gate counts aligned rows independently of time.
        constexpr Profile cheapGui{0.0, 0.0, 0.3396, 1.8009, 0.08616, 1.35, 1.30, false};
        work.profile = &cheapGui;
        work.sourceSize = QSize(2048, 2048);
        work.tileSize = work.sourceSize;
        QCOMPARE(choose(work), Path::FullFrame);
        work.sourceSize = QSize(2049, 2048); // Row padding exceeds the budget.
        work.tileSize = work.sourceSize;
        QCOMPARE(choose(work), Path::NativeTile);
        work.sourceSize = QSize(std::numeric_limits<int>::max(), std::numeric_limits<int>::max());
        QCOMPARE(choose(work), Path::NativeTile);
    }

    void adaptiveRenderingProfilesEveryBayer8Phase_data()
    {
        QTest::addColumn<GraphicsPixelFormat>("format");
        QTest::newRow("gr") << GraphicsPixelFormat::BayerGR8;
        QTest::newRow("gb") << GraphicsPixelFormat::BayerGB8;
        QTest::newRow("bg") << GraphicsPixelFormat::BayerBG8;
    }

    void adaptiveRenderingProfilesEveryBayer8Phase()
    {
        // The four 8-bit CFA phases share one demosaic kernel and profile.
        QFETCH(GraphicsPixelFormat, format);
        ImageViewBackend backend;
        backend.resize(1440, 900);
        backend.show();
        QVERIFY(QTest::qWaitForWindowExposed(&backend, graphics_test::hangLimitMs));
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        if (!QTest::qWaitFor([view] { return view->viewport()->size() == QSize(1440, 900); }, graphics_test::hangLimitMs))
            QSKIP("The screen cannot host a 1440x900 viewport.");
        backend.widget()->setZoomFactor(1.0);
        constexpr int side = 1024;
        backend.setImage(publishedImage(makeNativeImage(format, side, side)));
        QTRY_VERIFY(!backend.conversionBusy());
        QCOMPARE(backend.selectNativeRenderingPath(), ImageRenderingPolicy::Path::FullFrame);
        QVERIFY(!backend.nativeTileDisplayed());
        QCOMPARE(backend.widget()->image().size(), QSize(side, side));
    }

    void adaptiveRenderingPreservesNativeSamples_data()
    {
        QTest::addColumn<GraphicsPixelFormat>("format");
        QTest::newRow("bayer") << GraphicsPixelFormat::BayerRG8;
        QTest::newRow("mono") << GraphicsPixelFormat::Mono12p;
    }

    void adaptiveRenderingPreservesNativeSamples()
    {
        QFETCH(GraphicsPixelFormat, format);
        ImageViewBackend backend;
        backend.resize(1440, 900);
        backend.show();
        QVERIFY(QTest::qWaitForWindowExposed(&backend, graphics_test::hangLimitMs));
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        if (!QTest::qWaitFor([view] { return view->viewport()->size() == QSize(1440, 900); }, graphics_test::hangLimitMs))
            QSKIP("The screen cannot host a 1440x900 viewport.");
        backend.widget()->setZoomFactor(1.0);
        const bool bayer = format == GraphicsPixelFormat::BayerRG8;
        constexpr int side = 1024;
        const auto source = buildNativeImage(format, side, side, bayer ? side : side * 3 / 2,
            [bayer](std::uint8_t* bytes)
            {
                if (!bayer)
                {
                    // Position-dependent 12-bit codes, so a misplaced tile or
                    // readout cannot match the full-frame sample by accident.
                    const auto code = [](const int x, const int y) {
                        if (y == 512 && x == 3) return 0x52BU;
                        if (y == 512 && x == 2) return 0x224U;
                        return static_cast<unsigned>((x * 37 + y * 101 + 0x123) & 0xFFF);
                    };
                    for (int y = 0; y < side; ++y)
                    {
                        std::uint8_t* row = bytes + static_cast<std::size_t>(y) * (side * 3 / 2);
                        for (int x = 0; x < side; x += 2)
                        {
                            const unsigned first = code(x, y);
                            const unsigned second = code(x + 1, y);
                            row[x / 2 * 3] = static_cast<std::uint8_t>(first & 0xFF);
                            row[x / 2 * 3 + 1] = static_cast<std::uint8_t>((first >> 8) | ((second & 0xF) << 4));
                            row[x / 2 * 3 + 2] = static_cast<std::uint8_t>(second >> 4);
                        }
                    }
                    return;
                }
                for (int y = 0; y < side; ++y)
                    for (int x = 0; x < side; ++x)
                        bytes[y * side + x] = (x % 2 == y % 2) ? (x % 2 ? 200 : 120) : 40;
            });
        QSignalSpy hoverSpy(&backend, &ImageViewBackend::hoverInfoChanged);
        // Fit maps X3 to a preview pixel sampled at X2 on this viewport.
        const QPoint sample(bayer ? 512 : 3, 512);
        const QString expected = bayer ? QStringLiteral("Raw R 120 | RGB 120 40 200")
                                      : QStringLiteral("Mono 1323 (052B)");
        const QString expectedText = QStringLiteral("X%1 Y%2 | ").arg(sample.x()).arg(sample.y()) + expected;
        const auto hoverHasRawValue = [&] {
            sendMouseMove(view->viewport(), view->mapFromScene(QPointF(sample) + QPointF(0.25, 0.25)));
            // Cocoa can deliver an actual pointer event while the test window
            // settles. Look for the readout produced by the synthetic motion.
            return std::any_of(hoverSpy.cbegin(), hoverSpy.cend(), [&](const auto& emission) {
                return emission.at(0).toString() == expectedText;
            });
        };
        backend.setImage(publishedImage(source));
        QVERIFY(!backend.conversionBusy());
        QCOMPARE(backend.widget()->image().size(), QSize(side, side));
        const QColor fullPixel = backend.widget()->image().pixelColor(sample);
        hoverSpy.clear();
        QTRY_VERIFY(hoverHasRawValue());

        backend.widget()->setFitMode(true);
        QVERIFY(backend.fitSamplingDisplayed());
        if (!bayer)
        {
            QCOMPARE(backend.selectNativeRenderingPath(), ImageRenderingPolicy::Path::FitSampling);
            hoverSpy.clear();
            QTRY_VERIFY(hoverHasRawValue());
        }
        backend.widget()->setFitMode(false);
        QCOMPARE(backend.widget()->image().size(), QSize(side, side));
        QVERIFY(!backend.nativeTileDisplayed());

        backend.resize(320, 240);
        if (!bayer)
            QVERIFY(backend.widget()->setViewportCenter(QPointF(sample)));
        QTRY_VERIFY(backend.nativeTileDisplayed());
        const QRect tile = backend.displayedNativeTileRect();
        QVERIFY(tile.contains(sample));
        // The alignment margin keeps 1:1 density: a 1:1 tile drops no samples.
        QCOMPARE(backend.widget()->image().size(), tile.size());
        QCOMPARE(backend.widget()->image().pixelColor(sample - tile.topLeft()), fullPixel);
        hoverSpy.clear();
        QTRY_VERIFY(hoverHasRawValue());
        backend.widget()->setZoomFactor(64.0);
        QTRY_VERIFY(!backend.conversionBusy());
        QVERIFY(backend.nativeTileDisplayed());
        backend.widget()->setFitMode(true);
        QVERIFY(backend.fitSamplingDisplayed());
        backend.resize(1440, 900);
        backend.widget()->setZoomFactor(1.0);
        if (!bayer)
            backend.widget()->setViewportCenter(QPointF(sample));
        QTRY_COMPARE(backend.widget()->image().size(), QSize(side, side));
        QVERIFY(!backend.nativeTileDisplayed());
        QVERIFY(!backend.fitSamplingDisplayed());
        hoverSpy.clear();
        QTRY_VERIFY(hoverHasRawValue());

        const qint64 key = backend.widget()->image().cacheKey();
        QVERIFY(backend.widget()->setViewportCenter(QPointF(512, 480)));
        QCOMPARE(backend.widget()->image().cacheKey(), key);

        if (bayer)
        {
            backend.setColorView({ColorLayerModel::RGB, 0x05});
            QCOMPARE(backend.widget()->image().cacheKey(), key);
            QTRY_VERIFY(backend.nativeTileDisplayed());
            const QRect maskedTile = backend.displayedNativeTileRect();
            QVERIFY(maskedTile.contains(sample));
            QCOMPARE(backend.widget()->image().pixelColor(sample - maskedTile.topLeft()),
                     QColor(120, 0, 200));
            backend.setColorView({ColorLayerModel::RGB, 0x07});
            QVERIFY(!backend.nativeTileDisplayed());
        }

        backend.setImage(publishedImage(makeNativeImage(format, 2048, 2048)));
        backend.setImage(publishedImage(source));
        QTRY_VERIFY(!backend.conversionBusy());
        QVERIFY(!backend.nativeTileDisplayed());
        QCOMPARE(backend.widget()->image().pixelColor(sample), fullPixel);
    }

    void fullFrameMonoWindowRegeneratesFromNativeSource()
    {
        ImageViewBackend backend;
        backend.resize(320, 240);
        backend.widget()->setFitMode(true);
        const auto source = buildNativeImage(GraphicsPixelFormat::Mono12p, 2, 1, 3,
            [](std::uint8_t* row) {
                // Mono codes 0x52B and 0x720. The initial window drops the upper bits.
                row[0] = 0x2B;
                row[1] = 0x05;
                row[2] = 0x72;
            });
        backend.setImage(publishedImage(source));
        QCOMPARE(backend.selectNativeRenderingPath(), ImageRenderingPolicy::Path::FullFrame);
        const QImage previous = backend.widget()->image();
        QCOMPARE(previous.format(), QImage::Format_Grayscale8);
        QCOMPARE(previous.constScanLine(0)[0], 0x2B);
        QCOMPARE(backend.m_viewTransform.sourceImage().cacheKey(), previous.cacheKey());
        QVERIFY(backend.m_nativeConversionBuffer.isNull());

        ImageColorView window = backend.colorView();
        window.monoShift = 4;
        backend.setColorView(window);
        const QImage current = backend.widget()->image();
        QCOMPARE(current.format(), QImage::Format_Grayscale8);
        QCOMPARE(current.constScanLine(0)[0], 0x52);
        QCOMPARE(previous.constScanLine(0)[0], 0x2B);
        QCOMPARE(backend.m_viewTransform.sourceImage().cacheKey(), current.cacheKey());
        QVERIFY(backend.m_nativeConversionBuffer.isNull());
    }

    void diagnosticTimingFollowsDebugEpochAndSourceFanOut()
    {
        // Presentation is scheduled, so positive counts use QTRY and the
        // disabled case waits past one presentation turn before comparing.
        MultiSourceImageBackend backend;
        backend.resize(320, 240);
        const auto pixels = makeSolidRgba32(20, 10, 0, 0, 0);
        const auto samples = [&](const char* key) {
            return backend.diagnosticTiming().value(key).toObject().value("samples").toString();
        };
        backend.setImage(publishedImage(pixels), "a", "A");
        QTest::qWait(50);
        QCOMPARE(samples("fitConversion"), QString("0"));

        backend.setDiagnosticsEnabled(true);
        backend.setImage(publishedImage(pixels), "a", "A");
        QTRY_COMPARE(samples("fitConversion"), QString("1"));

        // A source created while Debug is enabled inherits the policy.
        backend.setImage(publishedImage(pixels), "b", "B");
        backend.setActiveSource("b");
        QTRY_COMPARE(samples("fitConversion"), QString("1"));

        // Disabling stops collection; re-enabling starts a fresh epoch.
        backend.setDiagnosticsEnabled(false);
        backend.setImage(publishedImage(pixels), "b", "B");
        QTest::qWait(50);
        QCOMPARE(samples("fitConversion"), QString("1"));
        backend.setDiagnosticsEnabled(true);
        QCOMPARE(samples("fitConversion"), QString("0"));
        backend.setImage(publishedImage(pixels), "b", "B");
        QTRY_COMPARE(samples("fitConversion"), QString("1"));
    }

    void nativePixelLabelCaptureMatchesPaintThreshold_data()
    {
        QTest::addColumn<double>("zoom");
        QTest::addColumn<bool>("labelsVisible");
        QTest::addColumn<int>("format");
        const double threshold = ImageViewWidget::kPixelLabelMinimumCellPixels;
        for (const auto format : {GraphicsPixelFormat::Mono8, GraphicsPixelFormat::Mono32}) {
            const auto name = QString::number(int(format));
            QTest::newRow(qPrintable(name + "-below")) << threshold - 0.5 << false << int(format);
            QTest::newRow(qPrintable(name + "-at")) << threshold << true << int(format);
            QTest::newRow(qPrintable(name + "-above")) << threshold + 0.5 << true << int(format);
        }
        QTest::newRow("bayer-below") << threshold - 0.5 << false << int(GraphicsPixelFormat::BayerRG8);
        // Bayer includes the Raw/channel qualifier; leave room for the whole label.
        QTest::newRow("bayer-readable") << 128.0 << true << int(GraphicsPixelFormat::BayerRG8);
    }

    void nativePixelLabelCaptureMatchesPaintThreshold()
    {
        QFETCH(double, zoom);
        QFETCH(bool, labelsVisible);
        QFETCH(int, format);
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(publishedImage(makeNativeImage(GraphicsPixelFormat(format), 64, 64)));
        QTRY_VERIFY(!backend.widget()->image().isNull());
        if (GraphicsPixelFormat(format) != GraphicsPixelFormat::Mono8)
            QTRY_VERIFY(backend.nativeTileDisplayed());
        backend.widget()->setZoomFactor(zoom);
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view != nullptr);
        const auto render = [&]() {
            QImage image(view->viewport()->size(), QImage::Format_RGB32);
            image.fill(Qt::white);
            QPainter painter(&image);
            view->viewport()->render(&painter, QPoint(), QRegion(), QWidget::DrawWindowBackground);
            return image;
        };
        auto presented = std::make_shared<bool>(false);
        backend.whenPresented([presented]() { *presented = true; });
        QTRY_VERIFY((render(), *presented));
        const QImage withLabels = render();
        backend.widget()->setPixelValueProvider([](const QPoint&) { return QString(); });
        QCOMPARE(withLabels != render(), labelsVisible);
    }

    void manualZoomActionsReachAndClampToExtendedLimit()
    {
        ImageViewWidget widget;
        widget.setImage(makeTile(QSize(16, 16)));
        widget.setZoomFactor(64);
        for (int i = 0; i < 30; ++i) widget.actionZoomIn()->trigger();
        QCOMPARE(widget.zoomPercent(), 102400.0);
        widget.actionZoomIn()->trigger();
        QCOMPARE(widget.zoomPercent(), 102400.0);
        widget.setZoomFactor(2048);
        QCOMPARE(widget.zoomPercent(), 102400.0);
        widget.actionZoomOut()->trigger();
        QVERIFY(widget.zoomPercent() < 102400.0);
        widget.resetZoom();
        QCOMPARE(widget.zoomPercent(), 100.0);
        widget.setZoomFactor(0);
        QCOMPARE(widget.zoomPercent(), 5.0);
    }

    void zoomStepFromFitStartsAtTheShownScale_data()
    {
        QTest::addColumn<QSize>("imageSize");
        QTest::addColumn<bool>("wheel");
        QTest::newRow("large image, actions") << QSize(2000, 1500) << false;
        QTest::newRow("large image, wheel") << QSize(2000, 1500) << true;
        QTest::newRow("small image, actions") << QSize(40, 30) << false;
        QTest::newRow("small image, wheel") << QSize(40, 30) << true;
    }

    void zoomStepFromFitStartsAtTheShownScale()
    {
        QFETCH(QSize, imageSize);
        QFETCH(bool, wheel);
        ImageViewWidget widget;
        widget.resize(400, 300);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget));
        widget.setImage(makeTile(imageSize));
        auto* view = widget.findChild<QGraphicsView*>();
        QVERIFY(view != nullptr);
        const auto step = [&](const bool zoomIn) {
            if (!wheel)
            {
                (zoomIn ? widget.actionZoomIn() : widget.actionZoomOut())->trigger();
                return;
            }
            const QPointF center = view->viewport()->rect().center();
            QWheelEvent event(center, view->viewport()->mapToGlobal(center), {}, QPoint(0, zoomIn ? 120 : -120),
                              Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(view->viewport(), &event);
        };
        const auto closeTo = [](const double actual, const double expected) {
            return std::abs(actual - expected) <= expected * 1e-9;
        };
        for (const bool zoomIn : {true, false})
        {
            widget.setFitMode(true);
            const double fitted = widget.zoomPercent();
            QVERIFY(fitted > 0.0 && !closeTo(fitted, 100.0));
            step(zoomIn);
            QVERIFY(!widget.isFitMode());
            QVERIFY2(closeTo(widget.zoomPercent(), zoomIn ? fitted * 1.2 : fitted / 1.2),
                     qPrintable(QStringLiteral("%1 -> %2").arg(fitted).arg(widget.zoomPercent())));
        }
    }

    void zoomOutKeepsAFitBelowTheManualMinimum()
    {
        ImageViewWidget widget;
        widget.resize(400, 300);
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget));
        widget.setImage(makeTile(QSize(16000, 20)));
        const double fitted = widget.zoomPercent();
        QVERIFY(fitted < Graphics2DViewportState::kMinimumZoomPercent);
        // 5% is the smallest manual zoom and would enlarge this image.
        widget.actionZoomOut()->trigger();
        QVERIFY(widget.isFitMode());
        QCOMPARE(widget.zoomPercent(), fitted);
        widget.actionZoomIn()->trigger();
        QVERIFY(!widget.isFitMode());
        QCOMPARE(widget.zoomPercent(), Graphics2DViewportState::kMinimumZoomPercent);
    }

    void rangePixelLabelsRenderAtMaximumZoom_data()
    {
        QTest::addColumn<double>("aspect");
        QTest::addColumn<int>("channel");
        QTest::addColumn<bool>("valid");
        for (double aspect : {1.0, 0.25, 4.0})
            for (auto channel : {RangeFrameChannel::Range, RangeFrameChannel::Intensity, RangeFrameChannel::Confidence})
                for (bool valid : {true, false}) {
                    const QByteArray name = QString("aspect-%1-channel-%2-%3")
                        .arg(aspect).arg(int(channel)).arg(valid ? "value" : "invalid").toLatin1();
                    QTest::newRow(name.constData()) << aspect << int(channel) << valid;
                }
    }

    void rangeGridOnlyChangesCellBoundaries_data()
    {
        QTest::addColumn<double>("aspect");
        QTest::addColumn<double>("zoom");
        QTest::addColumn<int>("rangeMode");
        for (double aspect : {0.25, 1.0, 4.0})
            for (double zoom : {36.0, 37.25})
                for (auto mode : {ScalarRangeMode::FrameAuto, ScalarRangeMode::Fixed, ScalarRangeMode::FirstFrame}) {
                    const QByteArray name = QString("%1-%2-%3").arg(aspect).arg(zoom).arg(int(mode)).toLatin1();
                    QTest::newRow(name.constData()) << aspect << zoom << int(mode);
                }
    }

    void rangeGridOnlyChangesCellBoundaries()
    {
        QFETCH(double, aspect);
        QFETCH(double, zoom);
        QFETCH(int, rangeMode);
        RangeSamples range;
        range.width = 4; range.height = 3;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.yScale = aspect;
        range.zValues = makeSpan<float>({-4, -4, 0, 4, -4, 999, 1, 4, -4, 3, -2, 0});
        range.validMask = makeSpan<std::uint8_t>({1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1});
        RangeImageDisplayOptions options;
        options.scalarRangeMode = static_cast<ScalarRangeMode>(rangeMode);
        const double extent = options.scalarRangeMode == ScalarRangeMode::Fixed ? 8 : 4;
        options.rainbowRanges.height = {-extent, extent};
        ImageViewBackend backend;
        backend.resize(720, 520);
        backend.show();
        backend.setRangeDisplayOptions(options);
        backend.setRangeFrame(publishedRange(range), RangeFrameChannel::Range);
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        backend.widget()->setPixelValueProvider([](const QPoint&) { return QString(); });
        const auto verifyColors = [&](double scale, bool gridExpected) {
            backend.widget()->setZoomFactor(scale);
            bool presented = false;
            backend.whenPresented([&] { presented = true; });
            QTRY_VERIFY(presented);
            QCoreApplication::processEvents();
            auto* viewport = view->viewport();
            const auto transform = view->viewportTransform();
            for (const int dpr : {1, 2}) {
                const auto devicePixelAt = [&](QPointF source) {
                    const QPointF device = transform.map(source) * dpr;
                    return QPoint(int(std::floor(device.x())), int(std::floor(device.y())));
                };
                QImage rendered(viewport->size() * dpr, QImage::Format_RGB32);
                rendered.setDevicePixelRatio(dpr);
                rendered.fill(Qt::white);
                {
                    QPainter painter(&rendered);
                    viewport->render(&painter, QPoint(), QRegion(), QWidget::DrawWindowBackground);
                }
                for (int y = 0; y < range.height; ++y)
                    for (int x = 0; x < range.width; ++x) {
                        const QPoint pixel = devicePixelAt(QPointF(x + 0.5, y + 0.5));
                        QVERIFY(rendered.rect().contains(pixel));
                        const auto actual = rendered.pixelColor(pixel);
                        const auto index = y * range.width + x;
                        const auto expected = range.validMask[index] == 0 ? kInvalidDataColor
                            : sampleRainbow((range.zValues[index] + extent) / (2 * extent));
                        QVERIFY(std::abs(actual.red() - qRound(expected[0] * 255)) <= 1);
                        QVERIFY(std::abs(actual.green() - qRound(expected[1] * 255)) <= 1);
                        QVERIFY(std::abs(actual.blue() - qRound(expected[2] * 255)) <= 1);
                    }
                const auto cellColor = rendered.pixelColor(devicePixelAt(QPointF(0.5, 0.5)));
                const auto changedPixelsAcross = [&](QPointF boundary, QPoint step) {
                    const QPoint seam = devicePixelAt(boundary);
                    int changed = 0;
                    for (int offset = -1; offset <= 1; ++offset)
                        if (rendered.pixelColor(seam + step * offset) != cellColor) ++changed;
                    return changed;
                };
                QCOMPARE(changedPixelsAcross(QPointF(1.0, 0.5), QPoint(1, 0)), gridExpected ? 1 : 0);
                QCOMPARE(changedPixelsAcross(QPointF(0.5, 1.0), QPoint(0, 1)), gridExpected ? 1 : 0);
            }
        };
        verifyColors(6, false);
        verifyColors(zoom, true);
    }

    void rangePixelLabelsRenderAtMaximumZoom()
    {
        QFETCH(double, aspect);
        QFETCH(int, channel);
        QFETCH(bool, valid);
        RangeSamples range;
        range.width = range.height = 3;
        range.lengthUnit = GraphicsLengthUnit::Micrometer;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.yScale = aspect;
        range.z.scale = 2;
        range.z.offset = 345;
        range.zValues = makeSpan<float>(std::vector<float>(9, 6000)); // The displayed physical value is 12345 micrometers.
        range.intensityValues = makeSpan<float>(std::vector<float>(9, 12345));
        range.confidenceValues = makeSpan<float>(std::vector<float>(9, 12345));
        range.validMask = makeSpan<std::uint8_t>(std::vector<std::uint8_t>(9, valid ? 1 : 0));
        range.intensityValidMask = range.confidenceValidMask = range.validMask;
        const RangeFrameChannel field = static_cast<RangeFrameChannel::Kind>(channel);
        const QString label = ImageHoverSampler::rangePixelValueText(
            GraphicsRangeReader(publishedRange(range)), field, GraphicsLengthDisplayUnit::Automatic, QPoint(1, 1));
        if (!valid) QCOMPARE(label, QString::fromUtf8("—"));
        else if (field == RangeFrameChannel::Range)
            QCOMPARE(label, QStringLiteral("12345\nµm"));
        else QCOMPARE(label, QStringLiteral("1.235e+04"));

        ImageViewBackend backend;
        backend.resize(480, 320);
        backend.show();
        backend.setRangeFrame(publishedRange(range), field);
        backend.widget()->setZoomFactor(1024);
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        QCoreApplication::processEvents();
        QVERIFY(backend.widget()->setViewportCenter(QPointF(1.5, 1.5)));
        bool presented = false;
        backend.whenPresented([&] { presented = true; });
        QTRY_VERIFY(presented);
        QCoreApplication::processEvents();
        const auto render = [&]() {
            QImage image(view->viewport()->size(), QImage::Format_RGB32);
            image.fill(Qt::white);
            QPainter painter(&image);
            view->viewport()->render(&painter, QPoint(), QRegion(), QWidget::DrawWindowBackground);
            return image;
        };
        const QRect cell = view->mapFromScene(QRectF(1, 1, 1, 1)).boundingRect()
            .adjusted(3, 3, -3, -3).intersected(view->viewport()->rect());
        QVERIFY(!cell.isEmpty());
        const QImage withLabels = render().copy(cell);
        backend.widget()->setPixelValueProvider([](const QPoint&) { return QString(); });
        QVERIFY2(withLabels != render().copy(cell), "The selected RangeFrame cell must contain painted label pixels.");
    }

    void nativeAlphaSurvivesConversion_data()
    {
        QTest::addColumn<int>("caseIndex");
        for (std::size_t i = 0U; i < alphaCases().size(); ++i)
            QTest::newRow(alphaCases()[i].name) << static_cast<int>(i);
    }

    void nativeAlphaSurvivesConversion()
    {
        QFETCH(int, caseIndex);
        const auto& entry = alphaCases()[static_cast<std::size_t>(caseIndex)];
        const PixelLayout& layout = entry.layout;
        const int componentBits = layout.bits;
        const int stride = rowBytesFor(layout, 3);
        ImageSamples image;
        image.width = 3;
        image.height = 2;
        image.format = layout.format;
        image.arrangement = layout.arrangement;
        image.stride = stride;
        image.bytes.assign(static_cast<std::size_t>(stride * 2), 0U);
        const unsigned maximum = (1U << componentBits) - 1U;
        for (int y = 0; y < image.height; ++y)
            for (int x = 0; x < image.width; ++x)
                for (int component = 0; component < 4; ++component)
                {
                    const unsigned value = component == 3 ? (x == 0 ? 0 : x == 1 ? maximum / 2 : maximum) : maximum;
                    for (int bit = 0; bit < componentBits; ++bit)
                    {
                        const int offset = (x * 4 + component) * componentBits + bit;
                        if (((value >> bit) & 1U) != 0U)
                            image.bytes[static_cast<std::size_t>(y * stride + offset / 8)] |=
                                static_cast<std::uint8_t>(1U << (offset % 8));
                    }
                }
        const auto handle = publishedImage(image);
        QVERIFY(handle);
        const GraphicsImageReader reader(handle);
        QImage buffer;
        const QImage converted = NativeImageConversion::convertGraphicsImageToQImage(reader, buffer, QSize(3, 2));
        QVERIFY(!converted.isNull());
        const ImageColorView redOnly{ColorLayerModel::RGB, 0x01U};
        const QSize tileSize(3, 2);
        const auto plan = ImageDisplayPlan::resolve(reader, redOnly, tileSize);
        const QImage tile = NativeImageConversion::convertNativeTile(
            reader, plan, QRect(QPoint(), tileSize), tileSize, redOnly, 0);
        QVERIFY(!tile.isNull());
        for (int x = 0; x < 3; ++x)
        {
            const int alpha = entry.alpha ? (x == 0 ? 0 : x == 1 ? 127 : 255) : 255;
            QCOMPARE(converted.pixelColor(x, 0).alpha(), alpha);
            QCOMPARE(tile.pixelColor(x, 0).alpha(), alpha);
            QCOMPARE(tile.pixelColor(x, 0).red(), 255);
            QCOMPARE(tile.pixelColor(x, 0).green(), 0);
            QCOMPARE(tile.pixelColor(x, 0).blue(), 0);
        }
    }

    void rgba32ViewRetainsAllocationAndDetaches()
    {
        auto owner = std::make_shared<std::vector<std::uint8_t>>(24, 0);
        const std::array<std::uint8_t, 4> sample{17, 123, 231, 67};
        std::copy(sample.begin(), sample.end(), owner->begin() + 16);
        const std::weak_ptr<const std::vector<std::uint8_t>> storage = owner;
        GraphicsFrameAssembler builder;
        auto borrowed = builder.borrow<std::uint8_t>(
            owner, owner->data(), owner->size(), GraphicsBorrow::Immutable).value();
        ImageSamples samples;
        samples.width = 2;
        samples.height = 2;
        samples.stride = 12;
        samples.format = GraphicsPixelFormat::RGBa8;
        samples.addTo(builder, borrowed, "image");
        const auto* const sourceData = borrowed.data();
        borrowed = {};
        auto frame = std::move(builder).publish().value();
        GraphicsImageHandle handle(frame, frame.images().front());

        QImage scratch;
        QImage view;
        QImage uniqueView;
        {
            const GraphicsImageReader reader(handle);
            view = NativeImageConversion::convertGraphicsImageToQImage(reader, scratch, QSize());
            QCOMPARE(view.format(), QImage::Format_RGBA8888);
            QCOMPARE(view.constBits(), sourceData);
            QCOMPARE(view.bytesPerLine(), 12);
            QCOMPARE(view.pixelColor(1, 1), QColor(17, 123, 231, 67));
            uniqueView = NativeImageConversion::convertGraphicsImageToQImage(reader, scratch, QSize());
            QVERIFY(uniqueView.bits() != sourceData);
        }
        handle.reset();
        frame = {};
        owner.reset();
        QVERIFY(!storage.expired());

        uniqueView = {};
        QVERIFY(!storage.expired()); // The view holds the source frame while it exists.
        QImage shared = view;
        view.scanLine(1)[4] = 99;
        QCOMPARE(view.pixelColor(1, 1), QColor(99, 123, 231, 67));
        QCOMPARE(shared.pixelColor(1, 1), QColor(17, 123, 231, 67));
        QVERIFY(!storage.expired());
        shared = {};
        QVERIFY(storage.expired());
        QCOMPARE(view.pixelColor(1, 1), QColor(99, 123, 231, 67));
    }

    void rgba32ViewFallsBackForOddStrideAndMask()
    {
        const auto source = buildNativeImage(
            GraphicsPixelFormat::RGBa8, 1, 2, 5, [](std::uint8_t* pixels) {
                const std::array<std::uint8_t, 4> sample{17, 123, 231, 67};
                std::copy(sample.begin(), sample.end(), pixels + 5);
            });
        QImage scratch;
        const auto sourceHandle = publishedImage(source);
        const GraphicsImageReader sourceReader(sourceHandle);
        const auto copied = NativeImageConversion::convertGraphicsImageToQImage(sourceReader, scratch, QSize());
        QVERIFY(copied.constBits() != sourceReader.data());
        QCOMPARE(copied.pixelColor(0, 1), QColor(17, 123, 231, 67));

        const auto aligned = makeSolidRgba32(2, 2, 17, 123, 231);
        const auto alignedHandle = publishedImage(aligned);
        const GraphicsImageReader alignedReader(alignedHandle);
        const auto masked = NativeImageConversion::convertGraphicsImageToQImage(
            alignedReader, scratch, QSize(), 0, 0x05U);
        QVERIFY(masked.constBits() != alignedReader.data());
        QCOMPARE(masked.pixelColor(1, 1), QColor(17, 0, 231));
        const auto sampled = NativeImageConversion::convertGraphicsImageToQImage(
            alignedReader, scratch, QSize(1, 1));
        QCOMPARE(sampled.size(), QSize(1, 1));
        QCOMPARE(sampled.pixelColor(0, 0), QColor(17, 123, 231));
    }

    void repeatedNativeImageKeepsPendingPixelLabels()
    {
        ImageViewBackend backend;
        backend.resize(320, 240);
        backend.show();
        backend.widget()->setFitMode(false);
        backend.widget()->setZoomFactor(64);
        const auto image = makeSolidRgba32(256, 256, 50, 50, 50, kRgbx32);
        backend.setImage(publishedImage(image));
        QTRY_VERIFY(backend.nativeTileDisplayed());
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        const auto render = [&]() {
            QImage result(view->viewport()->size(), QImage::Format_RGB32);
            result.fill(Qt::white);
            QPainter painter(&result);
            view->viewport()->render(&painter, QPoint(), QRegion(), QWidget::DrawWindowBackground);
            return result;
        };
        const QImage accepted = render();
        const QString captures = qEnvironmentVariable("GE_FLICKER_CAPTURE_DIR");
        if (!captures.isEmpty())
        {
            QVERIFY(QDir().mkpath(captures));
            QVERIFY(accepted.save(captures + QStringLiteral("/accepted.png")));
        }
        for (int frame = 0; frame < 20; ++frame)
        {
            backend.setImage(publishedImage(image));
            const QImage pending = render();
            QCOMPARE(pending, accepted);
            if (frame == 0 && !captures.isEmpty())
                QVERIFY(pending.save(captures + QStringLiteral("/pending.png")));
            auto presented = std::make_shared<bool>(false);
            backend.whenPresented([presented]() { *presented = true; });
            QTRY_VERIFY((render(), *presented));
            QCOMPARE(render(), accepted);
        }
    }

    void resizedNativeImageKeepsPresentationUntilTileReady_data()
    {
        QTest::addColumn<double>("zoom");
        QTest::addColumn<QSize>("nextSize");
        for (const double zoom : {1.0, 1.25, 3.7, 64.0})
            for (const QSize size : {QSize(900, 700), QSize(101, 79)})
                QTest::newRow(qPrintable(QStringLiteral("%1x-%2x%3").arg(zoom).arg(size.width()).arg(size.height())))
                    << zoom << size;
    }

    void resizedNativeImageKeepsPresentationUntilTileReady()
    {
        QFETCH(double, zoom);
        QFETCH(QSize, nextSize);
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(publishedImage(makeSolidRgba32(800, 600, 30, 60, 90, kRgbx32)));
        QTRY_VERIFY(backend.nativeTileDisplayed());
        backend.widget()->setZoomFactor(zoom);
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        const auto oldTransform = view->viewportTransform();
        QSignalSpy displayChanges(&backend, &ImageViewBackend::nativeTileDisplayedChanged);
        backend.setImage(publishedImage(makeSolidRgba32(nextSize.width(), nextSize.height(), 40, 70, 100, kRgbx32)));
        QVERIFY2(!backend.widget()->image().isNull(),
                 "Replacing image geometry must not expose an empty viewport while a tile is pending.");
        QCOMPARE(view->viewportTransform(), oldTransform);
        QVERIFY(backend.nativeTileDisplayed());
        auto presented = std::make_shared<bool>(false);
        backend.whenPresented([presented]() { *presented = true; });
        QTRY_VERIFY((view->viewport()->repaint(), *presented));
        QCOMPARE(backend.widget()->image().pixelColor(0, 0), QColor(40, 70, 100));
        const QRect exposed = view->viewportTransform().inverted().mapRect(QRectF(view->viewport()->rect()))
            .toAlignedRect().intersected(QRect(QPoint(), nextSize));
        QVERIFY(backend.displayedNativeTileRect().contains(exposed));
        QVERIFY(displayChanges.isEmpty());
    }

    void tilePixelLabelsRetainOnlyTheirTextSnapshot()
    {
        QObject context;
        NativeTileScheduler::PixelValues labels;
        NativeTileScheduler scheduler(&context,
            [&](const QImage&, const QRect&, NativeTileScheduler::PixelValues values) {
                labels = std::move(values);
                return true;
            }, []() {}, []() {});
        auto owner = std::make_shared<std::vector<std::uint8_t>>(800U * 600U * 4U, 0U);
        for (std::size_t i = 0; i + 3 < owner->size(); i += 4U)
        {
            (*owner)[i + 0] = 20;
            (*owner)[i + 1] = 30;
            (*owner)[i + 2] = 40;
            (*owner)[i + 3] = 255;
        }
        GraphicsFrameAssembler builder;
        auto borrowed = builder.borrow<std::uint8_t>(owner, owner->data(), owner->size(), GraphicsBorrow::Immutable).value();
        ImageSamples source;
        source.width = 800;
        source.height = 600;
        source.stride = 3200;
        source.format = GraphicsPixelFormat::RGBa8;
        source.addTo(builder, borrowed, "image");
        borrowed = {};
        auto frame = std::move(builder).publish().value();
        const std::weak_ptr<const std::vector<std::uint8_t>> storage = owner;
        owner.reset();
        NativeTileScheduler::Request request;
        request.source = imageHandle(frame, 0U);
        request.original = request.source;
        frame = {};
        request.plan = ImageDisplayPlan::resolve(request.source, request.colorView);
        request.sourceRect = QRect(10, 20, 2, 2);
        request.presentationSize = QSize(128, 128);
        request.capturePixelValues = true;
        scheduler.request(std::move(request), QRect(10, 20, 2, 2), false);
        QTRY_VERIFY(static_cast<bool>(labels));
        QTRY_VERIFY(storage.expired());
        QCOMPARE(labels(QPoint(10, 20)), QStringLiteral("R 20\nG 30\nB 40"));
        QVERIFY(labels(QPoint(9, 20)).isEmpty());
    }

    void transparentNativeTilesReplaceRatherThanBlend()
    {
        ImageViewWidget widget;
        widget.resize(160, 120);
        widget.show();
        widget.setFitMode(false);
        widget.beginTiledContent(QSize(800, 600));
        auto* view = widget.findChild<QGraphicsView*>();
        const auto setTile = [&]() {
            const QRect rect = widget.visibleLogicalRect();
            QImage image(rect.size(), QImage::Format_ARGB32);
            image.fill(QColor(200, 40, 80, 128));
            return widget.setTileImage(image, rect);
        };
        QVERIFY(setTile());
        const auto render = [&]() {
            QImage result(view->viewport()->size(), QImage::Format_RGB32);
            result.fill(Qt::white);
            QPainter painter(&result);
            view->render(&painter);
            return result;
        };
        const QPoint sample = view->viewport()->rect().center();
        const QColor before = render().pixelColor(sample);
        const auto center = widget.viewportCenter();
        QVERIFY(widget.setViewportCenter(center + QPointF(10, 10)));
        QVERIFY(setTile());
        QCOMPARE(render().pixelColor(sample), before);
    }

    void fitGrowthPreservesScalarWindow()
    {
        auto values = std::make_shared<std::vector<float>>(1920 * 1280);
        for (int y = 0; y < 1280; ++y)
            for (int x = 0; x < 1920; ++x)
                (*values)[y * 1920 + x] = x < 960 ? -10.0F : 10.0F;
        GraphicsFrameAssembler builder;
        const auto borrowed = builder.borrow<std::uint8_t>(
            values,
            reinterpret_cast<const std::uint8_t*>(values->data()),
            values->size() * sizeof(float),
            GraphicsBorrow::Immutable).value();
        ImageSamples image;
        image.width = 1920;
        image.height = 1280;
        image.stride = 1920 * sizeof(float);
        image.format = GraphicsPixelFormat::Mono32f;
        image.addTo(builder, borrowed, "image");
        const auto imageHandleValue = imageHandle(std::move(builder).publish().value(), 0U);
        ImageViewBackend backend;
        backend.resize(50, 50);
        backend.show();
        QTest::qWait(30);
        backend.setImage(imageHandleValue);
        QCOMPARE(backend.widget()->image().pixelColor(0, 0).red(), 0);
        GraphicsDisplayOptions options;
        options.imageScalarAutoRange = false;
        options.imageScalarMinimum = -20;
        options.imageScalarMaximum = 20;
        backend.setDisplayOptions(options);
        QCOMPARE(backend.widget()->image().pixelColor(0, 0).red(), 64);
        backend.resize(640, 480);
        QTRY_VERIFY(backend.widget()->image().width() >=
            backend.widget()->fitPresentationSize(QSize(1920, 1280)).width());
        const auto displayed = backend.widget()->image();
        QCOMPARE(displayed.pixelColor(0, 0).red(), 64);
        QCOMPARE(displayed.pixelColor(displayed.width() - 1, 0).red(), 191);
        QVERIFY(!backend.colorView().scalarAutoRange);
        QCOMPARE((*values)[0], -10.0F);
        QCOMPARE((*values)[1919], 10.0F);
    }
    void fitGrowthBurstIsCoalescedAndCancelled()
    {
        ImageViewBackend backend;
        backend.resize(50, 50);
        backend.show();
        QTest::qWait(30);
        backend.setImage(publishedImage(makeSolidRgba32(1920, 1280, 200, 40, 80)));
        const auto initialKey = backend.widget()->image().cacheKey();
        // Deliver the burst in one event-loop turn. Timer delivery cannot race
        // these assertions, even if a slow runner exceeds the debounce interval.
        for (int width = 100; width <= 640; width += 20)
        {
            backend.resize(width, 480);
            QCOMPARE(backend.widget()->image().cacheKey(), initialKey);
        }
        QTest::qSleep(75); // Exceed the 50 ms deadline without dispatching events.
        QCOMPARE(backend.widget()->image().cacheKey(), initialKey);
        QTRY_VERIFY(backend.widget()->image().cacheKey() != initialKey);
        QVERIFY(backend.widget()->image().width() >=
            backend.widget()->fitPresentationSize(QSize(1920, 1280)).width());
        QCOMPARE(backend.widget()->image().pixelColor(0, 0), QColor(200, 40, 80));
        backend.resize(800, 600);
        // Clear/replace before yielding, while the resize refresh is still pending.
        backend.clearData();
        QTest::qWait(100);
        QVERIFY(backend.widget()->image().isNull());
        backend.setImage(publishedImage(makeSolidRgba32(1920, 1280, 10, 20, 30)));
        backend.resize(1000, 700);
        QImage replacement(8, 8, QImage::Format_RGB32);
        replacement.fill(Qt::green);
        backend.setImage(replacement);
        QTest::qWait(100);
        QCOMPARE(backend.widget()->image(), replacement);
    }
    void fitImageRecoversResolutionAfterViewportGrowth()
    {
        ImageViewBackend backend;
        backend.resize(50, 50);
        backend.show();
        QTest::qWait(30);
        backend.setImage(publishedImage(makeSolidRgba32(1920, 1280, 200, 40, 80)));
        const int initialWidth = backend.widget()->image().width();
        QVERIFY(initialWidth < 200);
        backend.resize(640, 480);
        QTRY_VERIFY(backend.widget()->image().width() >=
            backend.widget()->fitPresentationSize(QSize(1920, 1280)).width());
        QCOMPARE(backend.widget()->image().pixelColor(0, 0), QColor(200, 40, 80));
        QVERIFY(backend.widget()->isFitMode());
        backend.widget()->setFitMode(false);
        backend.widget()->setZoomFactor(1.0);
        QTRY_COMPARE(backend.widget()->image().size(), QSize(1920, 1280));
        QVERIFY(!backend.nativeTileDisplayed());
        backend.widget()->setFitMode(true);
        QTRY_VERIFY(!backend.nativeTileDisplayed());
        QTRY_VERIFY(backend.widget()->image().width() >=
            backend.widget()->fitPresentationSize(QSize(1920, 1280)).width());
    }

    void transparentPixelLabelsUseDisplayedBackgroundContrast()
    {
        ImageViewWidget widget;
        widget.resize(480, 320);
        QImage image(2, 2, QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        widget.setImage(image);
        widget.setPixelValueProvider([](const QPoint&) { return QStringLiteral("42"); });
        widget.show();
        widget.setZoomFactor(64);
        auto* view = widget.findChild<QGraphicsView*>();
        QVERIFY(view);
        QImage rendered(view->viewport()->size(), QImage::Format_ARGB32);
        rendered.fill(Qt::white);
        QPainter painter(&rendered);
        view->viewport()->render(&painter);
        painter.end();
        const QRect cell = view->mapFromScene(QRectF(0, 0, 1, 1)).boundingRect().adjusted(10, 10, -10, -10);
        int darkPixels = 0;
        for (int y = cell.top(); y <= cell.bottom(); ++y)
            for (int x = cell.left(); x <= cell.right(); ++x)
                if (rendered.rect().contains(x, y) && rendered.pixelColor(x, y).red() < 80) ++darkPixels;
        QVERIFY2(darkPixels > 5, "Transparent black source pixels need dark labels on the visible white background.");
    }

    void nativeMaximumZoomRasterBudget_data()
    {
        QTest::addColumn<int>("format");
        QTest::newRow("mono8") << int(GraphicsPixelFormat::Mono8);
        QTest::newRow("rgb24") << int(GraphicsPixelFormat::RGB8);
        QTest::newRow("mono12-packed") << int(GraphicsPixelFormat::Mono12p);
        QTest::newRow("rgb48") << int(GraphicsPixelFormat::RGB16);
        QTest::newRow("bayer-rg8") << int(GraphicsPixelFormat::BayerRG8);
        QTest::newRow("ycbcr422-ycbycr") << int(GraphicsPixelFormat::YCbCr422_8);
        QTest::newRow("ycbcr422-cbycry") << int(GraphicsPixelFormat::YCbCr422_8_CbYCrY);
    }

    void nativeMaximumZoomRasterBudget()
    {
        QFETCH(int, format);
        ImageViewBackend backend;
        backend.resize(1920, 1080);
        backend.show();
        backend.widget()->setFitMode(false);
        backend.widget()->setZoomFactor(1024);
        const auto nativeFormat = static_cast<GraphicsPixelFormat>(format);
        auto source = makeNativeImage(nativeFormat, 4096, 4096);
        const bool ycbcr = nativeFormat == GraphicsPixelFormat::YCbCr422_8
            || nativeFormat == GraphicsPixelFormat::YCbCr422_8_CbYCrY;
        const bool verifyColor = nativeFormat == GraphicsPixelFormat::BayerRG8 || ycbcr;
        if (nativeFormat == GraphicsPixelFormat::BayerRG8) {
            fillBayerRg8(source, [](int x, int y) {
                if (!(x & 1) && !(y & 1)) return 40 + (x / 2 % 4) * 40;
                if ((x & 1) && (y & 1)) return 180 - (x / 2 % 4) * 20;
                return 80 + (y / 2 % 4) * 20;
            });
        } else if (ycbcr) {
            const bool cbFirst = nativeFormat == GraphicsPixelFormat::YCbCr422_8_CbYCrY;
            auto* bytes = source.bytes.data();
            for (int y = 0; y < source.height; ++y) for (int x = 0; x < source.width; x += 2) {
                auto* pair = bytes + y * source.stride + x * 2;
                const quint8 y0 = 60 + (x / 2 % 4) * 20, y1 = y0 + 10;
                const quint8 cb = 90 + (x / 2 % 3) * 15, cr = 150 + (y % 3) * 15;
                pair[0] = cbFirst ? cb : y0;
                pair[1] = cbFirst ? y0 : cb;
                pair[2] = cbFirst ? cr : y1;
                pair[3] = cbFirst ? y1 : cr;
            }
        }
        const auto sourceHandle = publishedImage(source);
        QVERIFY(sourceHandle);
        const GraphicsImageReader sourceReader(sourceHandle);
        QImage referenceBuffer;
        const QImage reference = verifyColor ? NativeImageConversion::convertGraphicsImageToQImage(
            sourceReader, referenceBuffer, QSize(source.width, source.height), 1) : QImage();
        if (verifyColor) QVERIFY(!reference.isNull()); // Excluded from the timed native path.
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        QVector<double> milliseconds;
        qsizetype maximumTileBytes = 0;
        for (int frame = 0; frame < 24; ++frame) {
            QElapsedTimer timer;
            timer.start();
            backend.setImage(sourceHandle);
            const std::array<QPointF, 4> corners{QPointF(0, 0), QPointF(4096, 4096), QPointF(0, 4096), QPointF(4096, 0)};
            const QPointF center = frame < 4 ? corners[frame] : QPointF(2000.25 + frame * 3.25, 2000.75 + frame * 2.25);
            QVERIFY(backend.widget()->setViewportCenter(center));
            auto presented = std::make_shared<bool>(false);
            backend.whenPresented([presented] { *presented = true; });
            QElapsedTimer deadline;
            deadline.start();
            while (!*presented && deadline.elapsed() < graphics_test::hangLimitMs) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                QTest::qWait(1);
            }
            QVERIFY(*presented);
            if (frame >= 4) milliseconds.append(timer.nsecsElapsed() / 1000000.0);
            const auto& raster = backend.widget()->image();
            QVERIFY(!raster.isNull());
            if (nativeFormat == GraphicsPixelFormat::Mono8
                || nativeFormat == GraphicsPixelFormat::Mono16
                || nativeFormat == GraphicsPixelFormat::RGB8
                || nativeFormat == GraphicsPixelFormat::BGR8) {
                QVERIFY(!backend.nativeTileDisplayed());
                QCOMPARE(raster.constBits(), sourceReader.data());
                continue; // The raster aliases source storage and adds no tile allocation.
            }
            QVERIFY(backend.nativeTileDisplayed());
            const auto tileRect = backend.displayedNativeTileRect();
            QVERIFY2(raster.width() <= tileRect.width() && raster.height() <= tileRect.height(),
                "Magnification must use Qt nearest enlargement rather than allocate an enlarged native raster.");
            maximumTileBytes = std::max(maximumTileBytes, raster.sizeInBytes());
            QVERIFY2(raster.sizeInBytes() <= 1024 * 1024, "A maximum-zoom viewport tile must stay below 1 MiB.");
            QVERIFY(tileRect.contains(backend.widget()->visibleLogicalRect()));
            if (verifyColor) {
                QCOMPARE(raster.size(), tileRect.size());
                for (int y = 0; y < raster.height(); ++y) for (int x = 0; x < raster.width(); ++x)
                    QCOMPARE(raster.pixelColor(x, y), reference.pixelColor(tileRect.x() + x, tileRect.y() + y));
                if (frame == 0 || frame == 23) {
                    QImage painted(view->viewport()->size(), QImage::Format_RGB32);
                    painted.fill(Qt::white);
                    QPainter painter(&painted); view->viewport()->render(&painter); painter.end();
                    int verifiedCells = 0;
                    for (int y = tileRect.top(); y <= tileRect.bottom(); ++y) for (int x = tileRect.left(); x <= tileRect.right(); ++x) {
                        const QRect cell = view->mapFromScene(QRectF(x, y, 1, 1)).boundingRect()
                            .intersected(view->viewport()->rect().adjusted(16, 16, -16, -16));
                        if (cell.width() < 40 || cell.height() < 40) continue;
                        const QPoint cellCenter = view->mapFromScene(QPointF(x + 0.5, y + 0.5));
                        for (const QPoint sample : {cell.topLeft() + QPoint(8, 8), cell.bottomRight() - QPoint(8, 8)}) {
                            if (std::abs(sample.x() - cellCenter.x()) < 150 && std::abs(sample.y() - cellCenter.y()) < 100) continue;
                            QCOMPARE(painted.pixelColor(sample), reference.pixelColor(x, y));
                            ++verifiedCells;
                        }
                    }
                    QVERIFY2(verifiedCells > 0, "At least one visible cell color must match the full-frame decoder away from labels/grid.");
                }
            }
        }
        std::sort(milliseconds.begin(), milliseconds.end());
        qInfo() << "native 4K maximum zoom" << format << "viewport" << view->viewport()->size()
                << "dpr" << view->viewport()->devicePixelRatioF() << "maximumTileBytes" << maximumTileBytes
                << "apply-to-paint p50Ms" << milliseconds[10] << "p95Ms" << milliseconds[18];
        if (qEnvironmentVariableIsSet("GE_PIXEL_OVERLAY_ENFORCE_PAINT_BUDGET"))
            QVERIFY2(milliseconds[18] < 100.0, "Native maximum-zoom conversion through paint exceeds the 100 ms responsiveness budget.");
    }

    void pixelOverlay4kPanPaintBudget()
    {
        ImageViewWidget widget;
        widget.resize(960, 540);
        QImage image(4096, 4096, QImage::Format_Grayscale8);
        image.fill(90);
        widget.setImage(image);
        widget.setHoverSourceImage(image);
        widget.show();
        auto* view = widget.findChild<QGraphicsView*>();
        QVERIFY(view);
        QImage target(view->viewport()->size(), QImage::Format_ARGB32);
        for (const int factor : {4, 16, 64, 1024}) {
            widget.setZoomFactor(factor);
            QVector<double> milliseconds;
            for (int frame = 0; frame < 130; ++frame) {
                QElapsedTimer timer;
                timer.start();
                QVERIFY(widget.setViewportCenter(QPointF(2000 + frame * 0.2, 2000 + frame * 0.1)));
                QPainter painter(&target);
                view->viewport()->render(&painter);
                painter.end();
                if (frame >= 10) milliseconds.append(timer.nsecsElapsed() / 1000000.0);
            }
            std::sort(milliseconds.begin(), milliseconds.end());
            qInfo() << "4K pan/paint zoom" << factor << "p50Ms" << milliseconds[60]
                    << "p95Ms" << milliseconds[114] << "maxMs" << milliseconds.back();
            if (qEnvironmentVariableIsSet("GE_PIXEL_OVERLAY_ENFORCE_PAINT_BUDGET"))
                QVERIFY2(milliseconds[114] < 1000.0 / 60.0, "Native synthetic viewport pan/paint exceeds a 60 Hz budget.");
        }
    }

    void bayerPixelLabelsPreserveOriginalSamples_data()
    {
        QTest::addColumn<int>("bits");
        QTest::addColumn<int>("alignment");
        QTest::addColumn<QString>("phase");
        QTest::addColumn<int>("pattern");
        const std::array<QString, 4> phases = {"RGGB", "GRBG", "GBRG", "BGGR"};
        const std::array<int, 5> depths = {8, 10, 12, 14, 16};
        for (int pattern = 0; pattern < 4; ++pattern)
            for (const int depth : depths)
                for (const auto alignment : {ImageSampleOrder::Packed, ImageSampleOrder::LowBits,
                        ImageSampleOrder::HighBits, ImageSampleOrder::PackedPairs}) {
                    const bool hasGaps = depth > 8 && depth < 16;
                    const bool supported = alignment == ImageSampleOrder::Packed
                        || ((alignment == ImageSampleOrder::LowBits || alignment == ImageSampleOrder::HighBits) && hasGaps)
                        || (alignment == ImageSampleOrder::PackedPairs && hasGaps && depth <= 12);
                    if (!supported) continue;
                    const auto name = QString("%1-%2-%3").arg(phases[pattern]).arg(depth).arg(int(alignment));
                    QTest::newRow(qPrintable(name)) << depth << int(alignment) << phases[pattern] << pattern;
                }
    }

    void bayerPixelLabelsPreserveOriginalSamples()
    {
        QFETCH(int, bits);
        QFETCH(int, alignment);
        QFETCH(QString, phase);
        QFETCH(int, pattern);
        const auto expectedCode = [bits](int x, int y) {
            return ((1U << bits) - 1U - 19U * x - 23U * y) & ((1U << bits) - 1U);
        };
        const auto order = static_cast<Order>(alignment);
        const bool pairs = order == Order::PackedPairs;
        const bool words = bits > 8 && !pairs && order != Order::Packed;
        const PixelLayout layout = bayerLayout(pattern, bits, order);
        const int stride = rowBytesFor(layout, 7) + 7;
        ImageSamples source;
        source.width = 7;
        source.height = 5;
        source.format = layout.format;
        source.arrangement = layout.arrangement;
        source.stride = stride;
        source.bytes.assign(static_cast<std::size_t>(stride * 5), 0U);
        for (int y = 0; y < 5; ++y) {
            auto* row = source.bytes.data() + y * stride;
            for (int x = 0; x < 7; ++x) {
                unsigned code = expectedCode(x, y);
                if (pairs) {
                    // Two samples share three bytes: the low bits of both lie in the middle one.
                    auto* pair = row + x / 2 * 3;
                    pair[x % 2 * 2] = std::uint8_t(code >> (bits - 8));
                    pair[1] |= std::uint8_t((code & ((1U << (bits - 8)) - 1U)) << (x % 2 * 4));
                    continue;
                }
                if (words && order == Order::HighBits) code <<= 16 - bits;
                const int storedBits = words ? 16 : bits;
                for (int bit = 0; bit < storedBits; ++bit)
                    if (code & (1U << bit)) row[(x * storedBits + bit) / 8] |= 1U << ((x * storedBits + bit) % 8);
            }
        }
        const auto handle = publishedImage(source);
        QVERIFY(handle);
        const GraphicsImageReader reader(handle);
        QVERIFY(reader.isValid());
        const auto expected = [&](QPoint p) {
            return QString("Raw %1 %2").arg(phase[(p.y() % 2) * 2 + p.x() % 2]).arg(expectedCode(p.x(), p.y()));
        };
        const auto plan = ImageDisplayPlan::resolve(reader, {});
        for (int y = 0; y < source.height; ++y)
            for (int x = 0; x < source.width; ++x) {
                const QPoint p(x, y);
                QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, p), expected(p));
                QVERIFY(ImageHoverSampler::nativeHoverText(reader, plan, p).contains(expected(p)));
            }
        QVERIFY(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(-1, 0)).isEmpty());
        QVERIFY(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(7, 0)).isEmpty());

        // An odd requested ROI keeps the source CFA phase and code after tile alignment.
        QObject context;
        NativeTileScheduler::PixelValues labels;
        QImage raster;
        NativeTileScheduler scheduler(&context,
            [&](const QImage& image, const QRect&, NativeTileScheduler::PixelValues values) {
                raster = image;
                labels = std::move(values);
                return true;
            }, []() {}, []() {});
        NativeTileScheduler::Request request;
        request.source = handle;
        request.original = handle;
        request.plan = plan;
        const QRect roi(1, 1, 3, 3);
        request.sourceRect = NativeImageConversion::normalizedNativeTileRect(reader, plan, roi);
        request.presentationSize = request.sourceRect.size();
        request.capturePixelValues = true;
        scheduler.request(request, request.sourceRect, false);
        QTRY_VERIFY(bool(labels));
        const auto acceptedLabels = labels;
        const auto acceptedRaster = raster;
        for (int y = 1; y < 4; ++y)
            for (int x = 1; x < 4; ++x) QCOMPARE(labels(QPoint(x, y)), expected(QPoint(x, y)));
        QImage buffer;
        const auto reference = NativeImageConversion::convertGraphicsImageToQImage(reader, buffer, QSize());
        QCOMPARE(raster, reference.copy(request.sourceRect));
        QVERIFY(labels(QPoint(-1, 1)).isEmpty());
        const auto revision = publishedImage(makeBayerImage(7, 5));
        request.source = revision; // A separately owned revision, with zero codes.
        request.original = revision;
        request.plan = ImageDisplayPlan::resolve(request.source, request.colorView);
        ++request.sourceSerial;
        scheduler.request(request, request.sourceRect, false);
        QCOMPARE(labels(QPoint(1, 1)), expected(QPoint(1, 1)));
        QCOMPARE(raster, acceptedRaster);
        QTRY_COMPARE(labels(QPoint(1, 1)), QString("Raw B 0"));
        QCOMPARE(raster.pixelColor(0, 0), QColor(0, 0, 0));
        QCOMPARE(acceptedLabels(QPoint(1, 1)), expected(QPoint(1, 1)));
        QCOMPARE(acceptedRaster, reference.copy(request.sourceRect));
    }

    void floatingScalarUnavailableIsDistinctFromValidBlack()
    {
        const auto source = [this](const bool unavailable) {
            return floatScalarSource({0.0F, unavailable ? std::numeric_limits<float>::quiet_NaN() : 0.0F,
                                      1.0F, 0.5F}, 2, 2);
        };
        ImageViewBackend backend;
        backend.resize(320, 240);
        backend.show();
        backend.widget()->setFitMode(false);
        const auto image = source(true);
        const auto handle = publishedImage(image);
        QVERIFY(handle);
        backend.setImage(handle);
        QTRY_VERIFY(!backend.conversionBusy());
        const auto displayed = backend.widget()->image();
        QCOMPARE(displayed.size(), QSize(2, 2));
        QCOMPARE(displayed.pixelColor(0, 0), QColor(Qt::black));
        const auto missing = displayed.pixelColor(1, 0);
        QVERIFY(missing != QColor(Qt::black));
        QVERIFY(missing.red() != missing.green() || missing.green() != missing.blue());
        QCOMPARE(displayed.pixelColor(0, 1), QColor(Qt::white));
        const GraphicsImageReader reader(handle);
        const auto plan = ImageDisplayPlan::resolve(reader, {});
        auto tilePlan = plan;
        tilePlan.markUnavailableSamples = true;
        const auto tile = NativeImageConversion::convertNativeTile(
            reader, tilePlan, QRect(0, 0, 2, 2), QSize(2, 2), {}, 1);
        QVERIFY(!tile.isNull());
        QCOMPARE(tile.pixelColor(0, 0), QColor(Qt::black));
        QCOMPARE(tile.pixelColor(1, 0), missing);
        QCOMPARE(tile.pixelColor(0, 1), QColor(Qt::white));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(0, 0)), QStringLiteral("0"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(reader, plan, QPoint(1, 0)), QString::fromUtf8("—"));
        const auto measured = GraphicsCpu::measureRectangle(reader, {1., 0., 1., 1., 0.});
        QVERIFY(measured);
        QCOMPARE(measured.value().count, std::uint64_t(0));
        const auto measuredZero = GraphicsCpu::measureRectangle(reader, {0., 0., 1., 1., 0.});
        QVERIFY(measuredZero);
        QCOMPARE(measuredZero.value().count, std::uint64_t(1));
        QCOMPARE(measuredZero.value().mean, 0.0);
        QCOMPARE(graphicsImageScalarAt(reader, 0, 0), 0.0);
        QVERIFY(std::isnan(graphicsImageScalarAt(reader, 1, 0)));
        // The distinct marker is the interactive presentation, not the saved
        // raster or the measured native samples.
        const auto exported = backend.renderedSourceImage();
        QCOMPARE(exported.pixelColor(0, 0), QColor(Qt::black));
        QCOMPARE(exported.pixelColor(1, 0), QColor(Qt::black));

        const auto finite = source(false);
        backend.setImage(publishedImage(finite));
        QTRY_VERIFY(!backend.conversionBusy());
        QCOMPARE(backend.widget()->image().format(), QImage::Format_Grayscale8);
        QCOMPARE(backend.widget()->image().pixelColor(0, 0), QColor(Qt::black));
        QCOMPARE(backend.widget()->image().pixelColor(1, 0), QColor(Qt::black));
        QCOMPARE(backend.widget()->image().pixelColor(0, 1), QColor(Qt::white));
    }

    void floatingScalarUnavailablePositionsAcrossRows()
    {
        const float unavailable = std::numeric_limits<float>::quiet_NaN();
        const ImageSamples image = floatScalarSource({
            unavailable, 0.0F, unavailable, 0.5F, 1.0F, unavailable,
            0.0F, 1.0F, 0.5F, unavailable, 0.0F, unavailable}, 4, 3);
        const auto imageValue = publishedImage(image);
        QVERIFY(imageValue);
        const GraphicsImageReader reader(imageValue);
        auto plan = ImageDisplayPlan::resolve(reader, {});
        plan.markUnavailableSamples = true;
        const auto full = NativeImageConversion::convertNativeTile(
            reader, plan, QRect(0, 0, 4, 3), QSize(4, 3), {}, 1);
        QCOMPARE(full.size(), QSize(4, 3));
        const QColor expected[] = {Qt::magenta, Qt::black, Qt::magenta, QColor(128, 128, 128),
            Qt::white, Qt::magenta, Qt::black, Qt::white,
            QColor(128, 128, 128), Qt::magenta, Qt::black, Qt::magenta};
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 4; ++x)
                QCOMPARE(full.pixelColor(x, y), expected[y * 4 + x]);
        const auto crop = NativeImageConversion::convertNativeTile(
            reader, plan, QRect(1, 0, 2, 3), QSize(2, 3), {}, 1);
        QCOMPARE(crop.size(), QSize(2, 3));
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 2; ++x)
                QCOMPARE(crop.pixelColor(x, y), expected[y * 4 + x + 1]);
    }

    void pixelLabelsReadRawCodesAndPhysicalRange()
    {
        auto mono = makeNativeImage(GraphicsPixelFormat::Mono16, 2, 2);
        const quint16 code = 54321;
        std::memcpy(mono.bytes.data(), &code, sizeof(code));
        const auto monoHandle = publishedImage(mono);
        const GraphicsImageReader monoReader(monoHandle);
        const auto monoPlan = ImageDisplayPlan::resolve(monoReader, {});
        QCOMPARE(ImageHoverSampler::nativePixelValueText(monoReader, monoPlan, QPoint(0, 0)), QString("54321"));
        auto scalar = makeNativeImage(GraphicsPixelFormat::Mono32f, 2, 2);
        const float value = -123.456F;
        std::memcpy(scalar.bytes.data(), &value, sizeof(value));
        const auto scalarHandle = publishedImage(scalar);
        const GraphicsImageReader scalarReader(scalarHandle);
        const auto scalarPlan = ImageDisplayPlan::resolve(scalarReader, {});
        QCOMPARE(ImageHoverSampler::nativePixelValueText(scalarReader, scalarPlan, QPoint(0, 0)), QString("-123.5"));
        const float invalid = std::numeric_limits<float>::quiet_NaN();
        auto scalarInvalid = scalar;
        std::memcpy(scalarInvalid.bytes.data(), &invalid, sizeof(invalid));
        const auto scalarInvalidHandle = publishedImage(scalarInvalid);
        const GraphicsImageReader scalarInvalidReader(scalarInvalidHandle);
        QCOMPARE(ImageHoverSampler::nativePixelValueText(scalarInvalidReader, scalarPlan, QPoint(0, 0)), QString::fromUtf8("—"));
        const auto rgb = makeSolidRgba32(2, 2, 17, 123, 231);
        const auto rgbHandle = publishedImage(rgb);
        const GraphicsImageReader rgbReader(rgbHandle);
        const auto rgbPlan = ImageDisplayPlan::resolve(rgbReader, {});
        QCOMPARE(ImageHoverSampler::nativePixelValueText(rgbReader, rgbPlan, QPoint(0, 0)), QString("R 17\nG 123\nB 231"));
        RangeSamples range;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.width = range.height = 2;
        range.zValues = makeSpan<float>({2, 0, 4, 5});
        range.z.scale = 3;
        range.z.offset = 10;
        range.validMask = makeSpan<std::uint8_t>({1, 0, 1, 1});
        QCOMPARE(ImageHoverSampler::rangePixelValueText(GraphicsRangeReader(publishedRange(range)), RangeFrameChannel::Range,
            GraphicsLengthDisplayUnit::Millimeter, QPoint(0, 0)), QString("16\nmm"));
        QCOMPARE(ImageHoverSampler::rangePixelValueText(GraphicsRangeReader(publishedRange(range)), RangeFrameChannel::Range,
            GraphicsLengthDisplayUnit::Millimeter, QPoint(1, 0)), QString::fromUtf8("—"));
    }

    void ycbcr422TileLabelsKeepSubmittedOriginalCodes()
    {
        using namespace GraphicsStandardYcbcr422SourceFixture;
        for (const auto& fixture : cases)
        {
            auto raw = bytes(fixture);
            const auto make = [&]() {
                const GraphicsImageSource source{raw.data(), width, height, fixture.format, stride, raw.size()};
                return GraphicsFrame::fromImage(source);
            };
            auto frame = make();
            QVERIFY(frame);
            const QPoint pixel(3, 1);
            const GraphicsImageHandle source = imageHandle(frame.value(), 0U);
            const GraphicsImageReader sourceReader(source);
            const auto plan = ImageDisplayPlan::resolve(sourceReader, {});
            QCOMPARE(ImageHoverSampler::nativePixelValueText(sourceReader, plan, pixel), QString("Y 20\nCb 0\nCr 255"));
            QVERIFY(ImageHoverSampler::nativeHoverText(sourceReader, plan, pixel).contains(QString("YCbCr 20 0 255")));
            QObject context;
            NativeTileScheduler::PixelValues labels;
            QImage raster;
            NativeTileScheduler scheduler(&context,
                [&](const QImage& image, const QRect&, NativeTileScheduler::PixelValues values) {
                    raster = image;
                    labels = std::move(values);
                    return true;
                }, []() {}, []() {});
            NativeTileScheduler::Request request;
            request.source = source;
            request.original = source;
            request.plan = plan;
            request.sourceRect = NativeImageConversion::normalizedNativeTileRect(sourceReader, plan, QRect(pixel, QSize(1, 1)));
            QCOMPARE(request.sourceRect, QRect(2, 1, 2, 1));
            request.presentationSize = request.sourceRect.size();
            request.capturePixelValues = true;
            scheduler.request(request, request.sourceRect, false);
            QTRY_VERIFY(bool(labels));
            QCOMPARE(labels(QPoint(2, 1)), QString("Y 250\nCb 0\nCr 255"));
            QCOMPARE(labels(pixel), QString("Y 20\nCb 0\nCr 255"));
            QCOMPARE(raster.pixelColor(1, 0), QColor(198, 0, 0, 255));
            const auto accepted = labels;
            raw[stride + 6 + (fixture.cbFirst ? 1 : 0)] = 50;
            auto next = make();
            QVERIFY(next);
            request.source = imageHandle(next.value(), 0U);
            request.original = request.source;
            request.plan = ImageDisplayPlan::resolve(request.source, {});
            ++request.sourceSerial;
            scheduler.request(request, request.sourceRect, false);
            QCOMPARE(labels(pixel), QString("Y 20\nCb 0\nCr 255"));
            QTRY_COMPARE(labels(pixel), QString("Y 50\nCb 0\nCr 255"));
            QCOMPARE(raster.pixelColor(1, 0), QColor(228, 3, 0, 255));
            QCOMPARE(accepted(pixel), QString("Y 20\nCb 0\nCr 255"));
        }
    }

    void nativeSignedWideReadoutMatchesMeasurement()
    {
        constexpr int width = 2, height = 2, stride = 11;
        const std::array<std::int32_t, 4> expected{-16777217, -16777216, 0, 16777217};
        // Use the existing reserved native image path: copied source ingress
        // can compact the rows, while the readers must also handle padded rows.
        const auto image = buildNativeImage(GraphicsPixelFormat::Data32s, width, height, stride,
            [&](std::uint8_t* bytes) {
                std::memset(bytes, 0xAD, stride * height);
                for (int y = 0; y < height; ++y)
                    std::memcpy(bytes + y * stride, expected.data() + y * width, width * sizeof(std::int32_t));
            });
        const auto handle = publishedImage(image);
        QVERIFY(handle);
        const GraphicsImageReader imageReader(handle);
        QVERIFY(imageReader.isValid());
        QCOMPARE(image.stride, stride);
        QCOMPARE(image.format, GraphicsPixelFormat::Data32s);
        const auto plan = ImageDisplayPlan::resolve(imageReader, {});
        const auto bounds = graphicsImageScalarRange(imageReader);
        QCOMPARE(bounds.first, double(expected.front()));
        QCOMPARE(bounds.second, double(expected.back()));
        QImage conversionBuffer;
        const auto displayed = NativeImageConversion::convertGraphicsImageToQImage(
            imageReader, conversionBuffer, {}, 1);
        QCOMPARE(displayed.size(), QSize(width, height));

        using Channel = GraphicsCpu::AnalysisPixelChannel;
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x)
        {
            const auto value = expected[static_cast<std::size_t>(y * width + x)];
            QCOMPARE(graphicsImageScalarAt(imageReader, x, y), double(value));
            const auto original = GraphicsCpu::sampleAnalysisPixel(imageReader, x, y, Channel::Raw);
            QVERIFY(original && *original == double(value));
            const auto measured = GraphicsCpu::measureRectangle(imageReader, {double(x), double(y), 1., 1., 0.});
            QVERIFY(measured);
            QCOMPARE(measured.value().count, std::uint64_t(1));
            QCOMPARE(measured.value().mean, double(value));
            const auto text = QString::number(value);
            QCOMPARE(ImageHoverSampler::nativePixelValueText(imageReader, plan, QPoint(x, y)), text);
            QCOMPARE(ImageHoverSampler::nativeHoverText(imageReader, plan, QPoint(x, y)),
                     QStringLiteral("X%1 Y%2 | Mono %3").arg(x).arg(y).arg(text));
            const auto shade = int(std::lround(255.0 * (value - double(expected.front()))
                / (double(expected.back()) - double(expected.front()))));
            QCOMPARE(displayed.pixelColor(x, y), QColor(shade, shade, shade));
        }
        // These independent adjacent stored values lie above Float32's
        // exact integer domain but may share the same display shade.
        QCOMPARE(displayed.pixelColor(0, 0), displayed.pixelColor(1, 0));
        QVERIFY(ImageHoverSampler::nativePixelValueText(imageReader, plan, QPoint(0, 0))
            != ImageHoverSampler::nativePixelValueText(imageReader, plan, QPoint(1, 0)));
    }

    void mono1pTileLabelsKeepSubmittedOriginalCodes()
    {
        using namespace GraphicsStandardMono1pSourceFixture;
        constexpr int stride = 3;
        auto raw = bytes(stride);
        const auto make = [&]() {
            const GraphicsImageSource source{raw.data(), width, height, GraphicsPixelFormat::Mono1p, stride, raw.size()};
            return GraphicsFrame::fromImage(source);
        };
        auto frame = make();
        QVERIFY(frame);
        const QPoint pixel(12, 1);
        const GraphicsImageHandle source = imageHandle(frame.value(), 0U);
        const GraphicsImageReader sourceReader(source);
        const auto plan = ImageDisplayPlan::resolve(sourceReader, {});
        QCOMPARE(ImageHoverSampler::nativePixelValueText(sourceReader, plan, pixel), QString("1"));
        QCOMPARE(ImageHoverSampler::nativeHoverText(sourceReader, plan, pixel), QString("X12 Y1 | Mono 1"));
        QObject context;
        NativeTileScheduler::PixelValues labels;
        QImage raster;
        NativeTileScheduler scheduler(&context,
            [&](const QImage& image, const QRect&, NativeTileScheduler::PixelValues values) {
                raster = image;
                labels = std::move(values);
                return true;
            }, []() {}, []() {});
        NativeTileScheduler::Request request;
        request.source = source;
        request.original = source;
        request.plan = plan;
        request.sourceRect = NativeImageConversion::normalizedNativeTileRect(sourceReader, plan, QRect(pixel, QSize(1, 1)));
        QCOMPARE(request.sourceRect, QRect(8, 1, 5, 1));
        request.presentationSize = request.sourceRect.size();
        request.capturePixelValues = true;
        scheduler.request(request, request.sourceRect, false);
        QTRY_VERIFY(bool(labels));
        QCOMPARE(labels(QPoint(11, 1)), QString("0"));
        QCOMPARE(labels(pixel), QString("1"));
        QCOMPARE(raster.pixelColor(4, 0), QColor(255, 255, 255));
        const auto accepted = labels;
        raw[stride + 1] &= 0xEFU; // The last measured sample becomes zero; other bits are unchanged.
        auto next = make();
        QVERIFY(next);
        request.source = imageHandle(next.value(), 0U);
        request.original = request.source;
        request.plan = ImageDisplayPlan::resolve(request.source, {});
        ++request.sourceSerial;
        scheduler.request(request, request.sourceRect, false);
        QCOMPARE(labels(pixel), QString("1"));
        QTRY_COMPARE(labels(pixel), QString("0"));
        QCOMPARE(raster.pixelColor(4, 0), QColor(0, 0, 0));
        QCOMPARE(accepted(pixel), QString("1"));
    }

    void rgb8a32TileLabelsKeepSubmittedThreeCodes()
    {
        using namespace GraphicsStandardRgbAlignedSourceFixture;
        auto raw = bytes();
        const auto make = [&]() {
            const GraphicsImageSource source{raw.data(), width, height, GraphicsPixelFormat::RGB8a32, stride, raw.size()};
            return GraphicsFrame::fromImage(source);
        };
        auto frame = make();
        QVERIFY(frame);
        const QPoint pixel(2, 1);
        const GraphicsImageHandle source = imageHandle(frame.value(), 0U);
        const GraphicsImageReader sourceReader(source);
        const auto plan = ImageDisplayPlan::resolve(sourceReader, {});
        QCOMPARE(ImageHoverSampler::nativePixelValueText(sourceReader, plan, pixel), QString("R 8\nG 90\nB 170"));
        QCOMPARE(ImageHoverSampler::nativeHoverText(sourceReader, plan, pixel), QString("X2 Y1 | RGB 8 90 170"));
        QObject context;
        NativeTileScheduler::PixelValues labels;
        QImage raster;
        NativeTileScheduler scheduler(&context,
            [&](const QImage& image, const QRect&, NativeTileScheduler::PixelValues values) {
                raster = image;
                labels = std::move(values);
                return true;
            }, []() {}, []() {});
        NativeTileScheduler::Request request;
        request.source = source;
        request.original = source;
        request.plan = plan;
        request.sourceRect = NativeImageConversion::normalizedNativeTileRect(sourceReader, plan, QRect(pixel, QSize(1, 1)));
        QCOMPARE(request.sourceRect, QRect(2, 1, 1, 1));
        request.presentationSize = request.sourceRect.size();
        request.capturePixelValues = true;
        scheduler.request(request, request.sourceRect, false);
        QTRY_VERIFY(bool(labels));
        QCOMPARE(labels(pixel), QString("R 8\nG 90\nB 170"));
        QCOMPARE(raster.pixelColor(0, 0), QColor(8, 90, 170, 255));
        const auto accepted = labels;
        raw[stride + 4 * 2] = 9;
        auto next = make();
        QVERIFY(next);
        request.source = imageHandle(next.value(), 0U);
        request.original = request.source;
        request.plan = ImageDisplayPlan::resolve(request.source, {});
        ++request.sourceSerial;
        scheduler.request(request, request.sourceRect, false);
        QCOMPARE(labels(pixel), QString("R 8\nG 90\nB 170"));
        QTRY_COMPARE(labels(pixel), QString("R 9\nG 90\nB 170"));
        QCOMPARE(raster.pixelColor(0, 0), QColor(9, 90, 170, 255));
        QCOMPARE(accepted(pixel), QString("R 8\nG 90\nB 170"));
    }

    void rgbPlanarDirectViewKeepsSubmittedThreeCodes()
    {
        using namespace GraphicsStandardRgbPlanarSourceFixture;
        auto context = GraphicsFrameContext::local();
        const auto make = [&](bool next) -> GraphicsResult<GraphicsFrame> {
            const auto original = bytes(next);
            GraphicsFrameBuilder builder(context);
            builder.metadata().frameIndex = next ? 12U : 11U;
            std::array<GraphicsSamplePartSource, 3> parts{};
            for (std::size_t i = 0; i < parts.size(); ++i)
                parts[i] = {original[i].data(), original[i].size()};
            auto source = builder.addSourceComponent("rgb-source", layout(), parts.data(), parts.size(),
                                                     "RGB planes", "capture");
            source.capture().attributes.setReal("ExposureTime", 32.5, "us");
            builder.addImage("image", source, "RGB planes", "capture");
            return builder.publish();
        };
        const auto frame = make(false);
        QVERIFY(frame);
        ImageViewBackend backend;
        backend.resize(320, 240);
        backend.show();
        backend.widget()->setFitMode(false);
        backend.widget()->setZoomFactor(64);
        const QPoint pixel(2, 1);
        const GraphicsImageHandle original = imageHandle(frame.value(), 0U);
        const GraphicsImageReader originalReader(original);
        backend.setImage(original);
        QVERIFY(!backend.nativeTileDisplayed());
        QCOMPARE(backend.widget()->image().size(), QSize(width, height));
        QCOMPARE(backend.widget()->image().pixelColor(pixel), QColor(8, 90, 170, 255));
        const auto accepted = backend.widget()->image();
        QCOMPARE(ImageHoverSampler::nativeHoverText(originalReader, ImageDisplayPlan::resolve(originalReader, {}), pixel),
                 QString("X2 Y1 | R 8 G 90 B 170"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(originalReader, ImageDisplayPlan::resolve(originalReader, {}), pixel),
                 QString("R 8\nG 90\nB 170"));

        // RGB24 normally installs directly, rather than queuing a native
        // tile conversion. The actual direct raster and hover must change
        // together on the next ordinary source revision.
        auto next = make(true);
        QVERIFY(next);
        const GraphicsImageHandle replacement = imageHandle(next.value(), 0U);
        const GraphicsImageReader replacementReader(replacement);
        backend.setImage(replacement);
        QVERIFY(!backend.nativeTileDisplayed());
        QCOMPARE(backend.widget()->image().pixelColor(pixel), QColor(230, 11, 14, 255));
        QCOMPARE(ImageHoverSampler::nativeHoverText(replacementReader, ImageDisplayPlan::resolve(replacementReader, {}), pixel),
                 QString("X2 Y1 | R 230 G 11 B 14"));
        QCOMPARE(ImageHoverSampler::nativePixelValueText(replacementReader, ImageDisplayPlan::resolve(replacementReader, {}), pixel),
                 QString("R 230\nG 11\nB 14"));
        QCOMPARE(accepted.pixelColor(pixel), QColor(8, 90, 170, 255));
    }

    void rgbWordPlanarTileLabelsKeepSubmittedCodes_data()
    {
        QTest::addColumn<int>("wordCase");
        QTest::newRow("rgb10") << 0;
        QTest::newRow("rgb12") << 1;
        QTest::newRow("rgb16") << 2;
    }

    void rgbWordPlanarTileLabelsKeepSubmittedCodes()
    {
        using namespace GraphicsStandardRgbPlanarSourceFixture;
        QFETCH(int, wordCase);
        const auto& spec = wordCases[wordCase];
        auto frameContext = GraphicsFrameContext::local();
        const auto make = [&](bool next) -> GraphicsResult<GraphicsFrame> {
            const auto original = wordBytes(spec, next);
            GraphicsFrameBuilder builder(frameContext);
            builder.metadata().frameIndex = next ? 12U : 11U;
            std::array<GraphicsSamplePartSource, 3> parts{};
            for (std::size_t i = 0; i < parts.size(); ++i)
                parts[i] = {original[i].data(), original[i].size()};
            auto source = builder.addSourceComponent("rgb-source", wordLayout(spec), parts.data(), parts.size(),
                                                     "RGB planes", "capture");
            source.capture().attributes.setReal("ExposureTime", 32.5, "us");
            builder.addImage("image", source, "RGB planes", "capture");
            return builder.publish();
        };
        const auto frame = make(false);
        QVERIFY(frame);
        const QPoint pixel(2, 1);
        const auto expected = [&](bool next) {
            return QStringLiteral("R %1\nG %2\nB %3")
                .arg(wordCode(spec, pixel.x(), pixel.y(), 0, next))
                .arg(wordCode(spec, pixel.x(), pixel.y(), 1, next))
                .arg(wordCode(spec, pixel.x(), pixel.y(), 2, next));
        };
        const GraphicsImageHandle original = imageHandle(frame.value(), 0U);
        const GraphicsImageReader originalReader(original);
        const auto plan = ImageDisplayPlan::resolve(originalReader, {});
        QCOMPARE(ImageHoverSampler::nativePixelValueText(originalReader, plan, pixel), expected(false));
        const auto expectedHover = [&](bool next) {
            return QStringLiteral("X2 Y1 | R %1 G %2 B %3")
                .arg(wordCode(spec, 2, 1, 0, next))
                .arg(wordCode(spec, 2, 1, 1, next))
                .arg(wordCode(spec, 2, 1, 2, next));
        };
        QCOMPARE(ImageHoverSampler::nativeHoverText(originalReader, plan, pixel), expectedHover(false));
        const auto accepted = expected(false);
        ImageViewBackend backend;
        backend.resize(320, 240);
        backend.show();
        backend.widget()->setFitMode(false);
        backend.widget()->setZoomFactor(64);
        backend.setImage(original);
        QTRY_VERIFY(!backend.widget()->image().isNull());
        QCOMPARE(backend.widget()->image().pixelColor(pixel), QColor(8, 90, 170, 255));
        QTRY_COMPARE(backend.nativeHoverText(pixel), expectedHover(false));

        auto next = make(true);
        QVERIFY(next);
        const GraphicsImageHandle replacement = imageHandle(next.value(), 0U);
        const GraphicsImageReader replacementReader(replacement);
        const auto nextPlan = ImageDisplayPlan::resolve(replacementReader, {});
        QCOMPARE(ImageHoverSampler::nativePixelValueText(replacementReader, nextPlan, pixel), expected(true));
        QVERIFY(expected(true) != expected(false));
        QCOMPARE(ImageHoverSampler::nativeHoverText(replacementReader, nextPlan, pixel), expectedHover(true));
        const auto acceptedColor = backend.widget()->image().pixelColor(pixel);
        backend.setImage(replacement);
        QTRY_COMPARE(backend.nativeHoverText(pixel), expectedHover(true));
        QCOMPARE(backend.widget()->image().pixelColor(pixel), acceptedColor);
        QCOMPARE(accepted, expected(false));
    }

    void unitlessRangeLabelsShowBareNumbers()
    {
        RangeSamples range;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.width = range.height = 2;
        range.zValues = makeSpan<float>({3, 0, 4, 5});
        range.z.scale = 2;
        range.z.offset = 4;
        range.lengthUnit = GraphicsLengthUnit::Unspecified;
        const QPoint pixel(0, 0);
        const auto channel = RangeFrameChannel::Range;
        for (const auto display : {GraphicsLengthDisplayUnit::Automatic,
                                   GraphicsLengthDisplayUnit::Millimeter,
                                   GraphicsLengthDisplayUnit::Micrometer})
        {
            QCOMPARE(ImageHoverSampler::rangePixelValueText(GraphicsRangeReader(publishedRange(range)), channel, display, pixel),
                     QStringLiteral("10"));
        }
        const QString unitlessHover = ImageHoverSampler::rangeHoverText(publishedRange(range), channel, GraphicsLengthDisplayUnit::Micrometer, pixel);
        QVERIFY(unitlessHover.endsWith(QStringLiteral("Range 10")));
        QVERIFY(!unitlessHover.contains(QStringLiteral("mm")));
        QVERIFY(!unitlessHover.contains(QString::fromUtf8("µm")));

        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        QVERIFY(ImageHoverSampler::rangeHoverText(publishedRange(range), channel,
            GraphicsLengthDisplayUnit::Micrometer, pixel).endsWith(QString::fromUtf8("Range 10000 µm")));
    }

    void rangeAuxiliaryHoverKeepsNativeFloatValuesAndIndependentMask_data()
    {
        QTest::addColumn<bool>("confidence");
        QTest::newRow("confidence") << true;
        QTest::newRow("intensity") << false;
    }

    void rangeAuxiliaryHoverKeepsNativeFloatValuesAndIndependentMask()
    {
        QFETCH(bool, confidence);
        GraphicsFrameAssembler builder;
        RangeSamples range;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.width = range.height = 2;
        range.zValues = std::vector<float>{2.f, 3.f, 4.f, 5.f};
        range.validMask = std::vector<std::uint8_t>{1, 0, 1, 1};
        const float first = confidence ? 0.5f : 20.f;
        const float second = std::nextafter(first, confidence ? 1.f : 21.f);
        auto& values = confidence ? range.confidenceValues : range.intensityValues;
        auto& mask = confidence ? range.confidenceValidMask : range.intensityValidMask;
        values = std::vector<float>{first, second, 0.75f, 0.f};
        mask = std::vector<std::uint8_t>{1, 1, 0, 1};
        QVERIFY(publishedRange(range).isValid());
        const auto channel = confidence ? RangeFrameChannel::Confidence : RangeFrameChannel::Intensity;
        const QString field = confidence ? QStringLiteral("Confidence") : QStringLiteral("Intensity");
        const QString prefix = QStringLiteral(" | %1 ").arg(field);
        const auto unit = GraphicsLengthDisplayUnit::Millimeter;
        const auto firstValue = ImageHoverSampler::rangeChannelValueAt(publishedRange(range), channel, QPoint(0, 0));
        const auto secondValue = ImageHoverSampler::rangeChannelValueAt(publishedRange(range), channel, QPoint(1, 0));
        QVERIFY(firstValue && secondValue);
        QVERIFY(*firstValue == double(first));
        QVERIFY(*secondValue == double(second));
        QVERIFY(!GraphicsRangeReader(publishedRange(range)).value(RangeFrameChannel::Range, 1, 0, range.lengthUnit)); // a missing Z does not invalidate either auxiliary field
        const auto firstText = ImageHoverSampler::rangeHoverText(publishedRange(range), channel, unit, QPoint(0, 0));
        const auto secondText = ImageHoverSampler::rangeHoverText(publishedRange(range), channel, unit, QPoint(1, 0));
        bool firstOk = false, secondOk = false;
        const float firstCode = firstText.section(prefix, 1).toFloat(&firstOk);
        const float secondCode = secondText.section(prefix, 1).toFloat(&secondOk);
        QVERIFY2(firstOk && secondOk && firstCode == first && secondCode == second,
                 qPrintable(firstText + QStringLiteral(" vs ") + secondText));
        QVERIFY(firstText.section(prefix, 1) != secondText.section(prefix, 1));
        // The compact zoom label retains its intentional shorter policy.
        const QString compact = confidence ? QStringLiteral("0.5") : QStringLiteral("20");
        QCOMPARE(ImageHoverSampler::rangePixelValueText(GraphicsRangeReader(publishedRange(range)), channel, unit, QPoint(0, 0)), compact);
        QCOMPARE(ImageHoverSampler::rangePixelValueText(GraphicsRangeReader(publishedRange(range)), channel, unit, QPoint(1, 0)), compact);
        QVERIFY(ImageHoverSampler::rangeHoverText(publishedRange(range), channel, unit, QPoint(0, 1)).endsWith(field + QStringLiteral(" --")));
        QVERIFY(!ImageHoverSampler::rangeChannelValueAt(publishedRange(range), channel, QPoint(0, 1)));
        QVERIFY(ImageHoverSampler::rangeHoverText(publishedRange(range), channel, unit, QPoint(1, 1)).endsWith(field + QStringLiteral(" 0")));
        values = {};
        mask = {};
        QVERIFY(!ImageHoverSampler::rangeChannelValueAt(publishedRange(range), channel, QPoint(0, 0)));
    }

    void rangeHoverAndPixelLabelsKeepNanometrePitchAtOffset()
    {
        GraphicsFrameAssembler builder;
        RangeSamples range;
        range.width = 2;
        range.height = 1;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xOffset = 1000.0;
        range.xScale = 1.0e-6;
        range.yOffset = 2000.0;
        range.yScale = 1.0e-6;
        range.z.offset = 1000.0;
        range.z.scale = 1.0e-6;
        range.zValues = std::vector<float>{0.0F, 1.0F};
        const QPoint pixel(1, 0);
        QCOMPARE(ImageHoverSampler::rangePixelValueText(
                     GraphicsRangeReader(publishedRange(range)), RangeFrameChannel::Range,
                     GraphicsLengthDisplayUnit::Millimeter, pixel),
                 QStringLiteral("1000.000001\nmm"));
        const QString hover = ImageHoverSampler::rangeHoverText(publishedRange(range), RangeFrameChannel::Range,
            GraphicsLengthDisplayUnit::Millimeter, pixel);
        QVERIFY2(hover.contains(QStringLiteral("X1000.000001 mm")), qPrintable(hover));
        QVERIFY2(hover.contains(QStringLiteral("Y2000 mm")), qPrintable(hover));
        QVERIFY2(hover.contains(QStringLiteral("Range 1000.000001 mm")), qPrintable(hover));
    }

    void rangeReadoutAndMeasurementShareNativeValues_data()
    {
        QTest::addColumn<int>("coordinates");
        QTest::addColumn<bool>("unitless");
        const std::array<std::pair<RangeFrameXYCoordinateMode, const char*>, 4> modes{{
            {RangeFrameXYCoordinateMode::PixelGrid, "pixel"},
            {RangeFrameXYCoordinateMode::UniformPhysical, "uniform"},
            {RangeFrameXYCoordinateMode::ExplicitXY, "explicit"},
            {RangeFrameXYCoordinateMode::AffinePhysical, "affine"}}};
        for (const auto& [mode, name] : modes)
            for (bool unitless : {false, true}) {
                const QByteArray label = QByteArray(name) + (unitless ? "-unitless" : "-micrometres");
                QTest::newRow(label.constData()) << int(mode) << unitless;
            }
    }

    void rangeReadoutAndMeasurementShareNativeValues()
    {
        QFETCH(int, coordinates);
        QFETCH(bool, unitless);
        RangeSamples range;
        range.width = range.height = 2;
        range.xyCoordinateMode = static_cast<RangeFrameXYCoordinateMode>(coordinates);
        range.lengthUnit = unitless ? GraphicsLengthUnit::Unspecified : GraphicsLengthUnit::Micrometer;
        std::array<double, 4> worldX{0, 1, 0, 1}, worldY{0, 0, 1, 1};
        switch (range.xyCoordinateMode) {
        case RangeFrameXYCoordinateMode::PixelGrid:
            break;
        case RangeFrameXYCoordinateMode::UniformPhysical:
            range.xOffset = 100; range.yOffset = -20;
            range.xScale = 3; range.yScale = 5;
            worldX = {100, 103, 100, 103}; worldY = {-20, -20, -15, -15};
            break;
        case RangeFrameXYCoordinateMode::ExplicitXY:
            worldX = {100, 103, 99, 102}; worldY = {-20, -19, -15, -14};
            range.xValues = makeSpan<float>({100, 103, 99, 102});
            range.yValues = makeSpan<float>({-20, -19, -15, -14});
            break;
        case RangeFrameXYCoordinateMode::AffinePhysical:
            range.xOffset = 100; range.yOffset = -20;
            range.xScale = range.yScale = 0;
            range.xRowStep = -5; range.yColumnStep = 3;
            worldX = {100, 100, 95, 95}; worldY = {-20, -17, -20, -17};
            break;
        }
        range.z.scale = 2.5;
        range.z.offset = -5.0;
        range.zValues = makeSpan<float>({10, 20, 30, 40});
        range.validMask = makeSpan<std::uint8_t>({1, 0, 1, 1});
        range.intensityValues = makeSpan<float>({12.5F, 0.F, 20.25F, 33.F});
        range.intensityValidMask = makeSpan<std::uint8_t>({1, 1, 0, 1});
        range.confidenceValues = makeSpan<float>({0.25F, 0.5F, 0.75F, 1.F});
        range.confidenceValidMask = makeSpan<std::uint8_t>({0, 1, 1, 1});
        range.rangeField.displayName = "Height";
        range.intensityField.displayName = "Reflectance";
        range.confidenceField.displayName = "Quality";
        range.scalarValues = {{"Width", {1, 2, 3, 4}, {}}, {"echo", {5, 6, 7, std::numeric_limits<float>::quiet_NaN()}, {"e", "Second echo", ""}}};
        QVERIFY(publishedRange(range).isValid());

        // Independently known calibrated and native measurements, distinct
        // masks and raw sensor codes from the same ordinary GF source.
        struct Field {
            RangeFrameChannel channel;
            const char* name;
            std::array<double, 4> values;
            std::array<bool, 4> valid;
        };
        const std::array<Field, 5> fields{{
            {RangeFrameChannel::scalar("Width"), "Width", {1, 2, 3, 4}, {true, true, true, true}},
            {RangeFrameChannel::scalar("echo"), "Second echo", {5, 6, 7, 0}, {true, true, true, false}},
            {RangeFrameChannel::Range, "Height", {20, 45, 70, 95}, {true, false, true, true}},
            {RangeFrameChannel::Intensity, "Reflectance", {12.5, 0, 20.25, 33}, {true, true, false, true}},
            {RangeFrameChannel::Confidence, "Quality", {0.25, 0.5, 0.75, 1}, {false, true, true, true}}}};
        struct Display {
            GraphicsLengthDisplayUnit preference;
            GraphicsLengthUnit knownUnit;
            double knownFactor;
            const char* suffix;
        };
        const std::array<Display, 4> displays{{
            {GraphicsLengthDisplayUnit::Automatic, GraphicsLengthUnit::Micrometer, 1., "µm"},
            {GraphicsLengthDisplayUnit::Millimeter, GraphicsLengthUnit::Millimeter, .001, "mm"},
            {GraphicsLengthDisplayUnit::Micrometer, GraphicsLengthUnit::Micrometer, 1., "µm"},
            {GraphicsLengthDisplayUnit::Nanometer, GraphicsLengthUnit::Nanometer, 1000., "nm"}}};

        for (const auto& display : displays) {
            const double factor = unitless ? 1.0 : display.knownFactor;
            const auto outputUnit = unitless ? GraphicsLengthUnit::Unspecified : display.knownUnit;
            const QString symbol = unitless ? QString() : QString::fromUtf8(display.suffix);
            for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
                const auto index = static_cast<std::size_t>(2 * y + x);
                const auto number = [](double value) { return QString::number(value, 'g', 15); };
                const QString spaceUnit = symbol.isEmpty() ? QString() : QStringLiteral(" ") + symbol;
                const bool physical = range.xyCoordinateMode != RangeFrameXYCoordinateMode::PixelGrid;
                const QString coordinatesText = physical
                    ? QStringLiteral("X%1%2 Y%3%2").arg(number(worldX[index] * factor),
                        spaceUnit, number(worldY[index] * factor))
                    : QStringLiteral("X%1 Y%2").arg(x).arg(y);
                for (const auto& field : fields) {
                    const bool depth = field.channel == RangeFrameChannel::Range;
                    const double expected = field.values[index] * (depth ? factor : 1.0);
                    const double canonical = field.values[index] * (depth && !unitless ? .001 : 1.0);
                    const QPoint pixel(x, y);
                    const auto measured = GraphicsCpu::measureRectangle(GraphicsRangeReader(publishedRange(range)), field.channel, outputUnit,
                        {double(x), double(y), 1., 1., 0.});
                    QVERIFY(measured);
                    QCOMPARE(measured.value().total, std::uint64_t(1));
                    const auto numeric = ImageHoverSampler::rangeChannelValueAt(publishedRange(range), field.channel, pixel);
                    const auto hover = ImageHoverSampler::rangeHoverText(publishedRange(range), field.channel, display.preference, pixel);
                    const auto label = ImageHoverSampler::rangePixelValueText(GraphicsRangeReader(publishedRange(range)), field.channel, display.preference, pixel);
                    const QString prefix = coordinatesText + QStringLiteral(" | ") + QString::fromLatin1(field.name) + QLatin1Char(' ');
                    if (!field.valid[index]) {
                        QCOMPARE(measured.value().count, std::uint64_t(0));
                        QVERIFY(!numeric);
                        QCOMPARE(hover, prefix + QStringLiteral("--"));
                        QCOMPARE(label, QString::fromUtf8("—"));
                        continue;
                    }
                    QCOMPARE(measured.value().count, std::uint64_t(1));
                    QVERIFY(numeric);
                    QVERIFY(std::abs(*numeric - canonical) < 1.e-10);
                    QVERIFY(std::abs(measured.value().mean - expected) < 1.e-10);
                    if (depth) {
                        QCOMPARE(hover, prefix + number(expected) + spaceUnit);
                        QCOMPARE(label, number(expected) + (symbol.isEmpty() ? QString() : QStringLiteral("\n") + symbol));
                    } else {
                        QCOMPARE(hover, prefix + QString::number(expected, 'g', std::numeric_limits<float>::max_digits10));
                        QCOMPARE(label, QString::number(expected, 'g', 4));
                    }
                }
            }
        }
    }

    void viewerReadoutKeepsFullValuesWhenNarrow()
    {
        GraphicsFrameAssembler builder;
        RangeSamples range;
        range.width = range.height = 2;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xOffset = 1000.0;
        range.yOffset = 2000.0;
        range.z.offset = 1000.0;
        range.xScale = range.yScale = range.z.scale = 1.0e-6;
        range.zValues = std::vector<float>{0.0F, 1.0F, 2.0F, 3.0F};
        range.addTo(builder, "range", "Range");
        const auto frame = std::move(builder).publish();
        QVERIFY(frame);

        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.resize(240, 180);
        viewer.show();
        viewer.setFrame(frame.value());
        viewer.setDisplayMode(GraphicsDisplayMode::Range2D);
        const QString activePageId = QString::fromStdString(viewer.viewState().active2DSourceId);
        QVERIFY(!activePageId.isEmpty());
        QGraphicsView* view = nullptr;
        for (QWidget* page : viewer.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
        {
            if (page->property("graphicsSourceId").toString() == activePageId)
            {
                view = page->findChild<QGraphicsView*>();
                break;
            }
        }
        auto* overlay = viewer.findChild<QWidget*>(QStringLiteral("EngineViewportOverlay"));
        auto* label = viewer.findChild<QLabel*>(QStringLiteral("EngineViewportOverlayText"));
        QVERIFY(view && overlay && label);
        QWidget* const host = overlay->parentWidget();
        QVERIFY(host != nullptr && overlay->layout() != nullptr);
        QTRY_VERIFY(view->isVisible());
        QTRY_VERIFY(viewer.presentationStats().painted > 0U);
        QTRY_VERIFY(host->isVisible() && host->width() > 0);
        const auto pointA = QPointF(0.5, 0.5);
        const auto pointB = QPointF(1.5, 0.5);
        const QString valueA = QStringLiteral("X1000 mm Y2000 mm | Range 1000 mm");
        const QString valueB = QStringLiteral("X1000.000001 mm Y2000 mm | Range 1000.000001 mm");
        const QMargins overlayMargins = overlay->layout()->contentsMargins();
        const int availableWidth = std::max(60, host->width() - 2 * GraphicsViewportOverlay::kInsetPx
                                                      - overlayMargins.left() - overlayMargins.right());
        const int originalReadoutWidth = label->fontMetrics().horizontalAdvance(valueB);
        qInfo() << "Narrow readout before font adjustment: DPR" << viewer.devicePixelRatioF()
                << "viewport" << view->viewport()->size()
                << "host" << host->size()
                << "availableWidth" << availableWidth
                << "originalReadoutWidth" << originalReadoutWidth;
        // The Viewer enforces a minimum size, so the realized host can be wider
        // than the requested 240 px. Adapt the label font to the realized host
        // so the readout must elide regardless of the installed font.
        const int hostWidth = host->width();
        QFont font = label->font();
        int pixelSize = 1;
        for (; pixelSize <= hostWidth + 1; ++pixelSize)
        {
            font.setPixelSize(pixelSize);
            if (QFontMetrics(font).horizontalAdvance(valueB) > hostWidth)
                break;
        }
        QVERIFY2(pixelSize <= hostWidth + 1, "No pixel font size overflows the realized host");
        font.setPixelSize(pixelSize);
        label->setFont(font);
        const int fullReadoutWidth = label->fontMetrics().horizontalAdvance(valueB);
        QVERIFY2(fullReadoutWidth > hostWidth && fullReadoutWidth > availableWidth,
                 qPrintable(QStringLiteral("Full readout width %1 must exceed host width %2 and available width %3")
                                .arg(fullReadoutWidth).arg(hostWidth).arg(availableWidth)));
        const auto accessible = [&]() {
            const auto* interface = QAccessible::queryAccessibleInterface(overlay);
            return interface ? interface->text(QAccessible::Name) : QString();
        };

        // A real hover reaches the Viewer through its active Range2D backend.
        sendMouseMove(view->viewport(), view->mapFromScene(pointB));
        QTRY_COMPARE(overlay->toolTip(), valueB);
        QCOMPARE(overlay->accessibleName(), valueB);
        QCOMPARE(accessible(), valueB);
        const QString narrowText = label->text();
        const QString expectedNarrow =
            label->fontMetrics().elidedText(valueB, Qt::ElideMiddle, availableWidth);
        QVERIFY(expectedNarrow != valueB);
        QCOMPARE(narrowText, expectedNarrow);
        QVERIFY(narrowText != valueB);
        QVERIFY(narrowText.size() < valueB.size());
        QVERIFY(label->fontMetrics().horizontalAdvance(narrowText) <= availableWidth);
        QVERIFY(overlay->testAttribute(Qt::WA_TransparentForMouseEvents));

        sendMouseMove(view->viewport(), view->mapFromScene(pointA));
        QTRY_COMPARE(overlay->toolTip(), valueA);
        QCOMPARE(accessible(), valueA);
        viewer.resize(1000, 400);
        QTRY_VERIFY(view->viewport()->width() > 700);
        sendMouseMove(view->viewport(), view->mapFromScene(pointB));
        QTRY_COMPARE(overlay->toolTip(), valueB);
        QCOMPARE(accessible(), valueB);
        QTRY_COMPARE(label->text(), valueB);

        viewer.clearData();
        QVERIFY(!overlay->isVisible());
        QVERIFY(overlay->toolTip().isEmpty());
        QVERIFY(overlay->accessibleName().isEmpty());
        QVERIFY(accessible().isEmpty());
    }

    void pixelOverlayUsesZoomAndOnlyVisibleCurrentSourceCells()
    {
        ImageViewWidget widget;
        widget.resize(480, 320);
        QImage image(4096, 4096, QImage::Format_Grayscale8);
        image.fill(50);
        widget.setImage(image);
        widget.show();
        auto* view = widget.findChild<QGraphicsView*>();
        QVERIFY(view);
        int reads = 0;
        QStringList values;
        QString current = "50";
        widget.setPixelValueProvider([&](const QPoint& pixel) {
            if (!image.rect().contains(pixel)) {
                QTest::qFail("Overlay sampled outside source bounds", __FILE__, __LINE__);
                return QString();
            }
            ++reads;
            values.append(current);
            return current;
        });
        const auto render = [&] {
            QImage result(view->viewport()->size(), QImage::Format_ARGB32);
            result.fill(Qt::transparent);
            QPainter painter(&result);
            view->viewport()->render(&painter);
            return result;
        };
        widget.setZoomFactor(4);
        render();
        QCOMPARE(reads, 0);
        widget.setZoomFactor(16);
        const auto gridOnly = render();
        QCOMPARE(reads, 0);
        int gridPixels = 0;
        for (int y = 40; y < gridOnly.height() - 40; ++y)
            for (int x = 40; x < gridOnly.width() - 40; ++x)
                if (gridOnly.pixelColor(x, y).red() != 50) ++gridPixels;
        QVERIFY(gridPixels > 0);
        widget.setZoomFactor(64);
        const auto withValues = render();
        QVERIFY(reads > 0);
        QVERIFY(reads < 100); // Work scales with viewport cells, independently of 16 MP source size.
        QVERIFY(values.contains("50"));
        current = "99";
        values.clear(); reads = 0;
        image.fill(99);
        widget.setImage(image);
        render();
        QVERIFY(values.contains("99"));
        QVERIFY(!values.contains("50"));
        if (qEnvironmentVariableIsSet("GE_PIXEL_OVERLAY_CAPTURE"))
            QVERIFY(withValues.save(qEnvironmentVariable("GE_PIXEL_OVERLAY_CAPTURE")));
        widget.setZoomFactor(4);
        reads = 0;
        render();
        QCOMPARE(reads, 0);
    }

    void pixelOverlayNativeFormatScreenshots()
    {
        const QString directory = qEnvironmentVariable("GE_PIXEL_OVERLAY_CAPTURE_DIR");
        ImageViewBackend backend;
        backend.resize(640, 480);
        backend.show();
        const QVector<GraphicsPixelFormat> formats = {
            GraphicsPixelFormat::Mono8, GraphicsPixelFormat::Mono16,
            GraphicsPixelFormat::Mono32f, GraphicsPixelFormat::RGBa8};
        const QStringList names = {"mono8", "mono16", "float32", "rgb"};
        for (int index = 0; index < formats.size(); ++index) {
            auto image = makeNativeImage(formats[index], 8, 6);
            auto* bytes = image.bytes.data();
            for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
                auto* row = bytes + y * image.stride;
                if (formats[index] == GraphicsPixelFormat::Mono8) row[x] = 25 + x * 25;
                else if (formats[index] == GraphicsPixelFormat::Mono16) {
                    const quint16 value = 1000 + x * 7000; std::memcpy(row + x * 2, &value, 2);
                } else if (formats[index] == GraphicsPixelFormat::Mono32f) {
                    const float value = x == 3 ? std::numeric_limits<float>::quiet_NaN() : -2.5F + x;
                    std::memcpy(row + x * 4, &value, 4);
                } else {
                    row[x * 4] = 20 + x * 25; row[x * 4 + 1] = 60; row[x * 4 + 2] = 220 - x * 25; row[x * 4 + 3] = 255;
                }
            }
            backend.setImage(publishedImage(image));
            backend.widget()->setZoomFactor(64);
            QTRY_VERIFY(!backend.widget()->image().isNull());
            QTest::qWait(50);
            if (!directory.isEmpty()) {
                QVERIFY(QDir().mkpath(directory));
                QVERIFY(backend.grab().save(directory + "/" + names[index] + ".png"));
            }
        }
        RangeSamples range;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.width = 8; range.height = 6;
        range.zValues = makeSpan<float>(std::vector<float>(48, 2.5F));
        range.z.scale = 3; range.z.offset = -4;
        std::vector<std::uint8_t> validMask(48, 1); validMask[19] = 0;
        range.validMask = makeSpan(std::move(validMask));
        backend.setRangeFrame(publishedRange(range), RangeFrameChannel::Range);
        backend.widget()->setZoomFactor(64);
        QTest::qWait(50);
        if (!directory.isEmpty()) QVERIFY(backend.grab().save(directory + "/range.png"));
    }
    void rectangleCreationNotifiesCommittedGeometryOnce()
    {
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        QWidget parent;
        LineProfileOverlayController controller(&scene, &view, &parent);
        controller.setImageSize(QSize(100, 80));
        QVector<AnalysisRegion> notifications;
        controller.setRegionChangedCallback([&](const AnalysisRegion& region) {
            notifications.append(region);
            const auto records = controller.regions();
            QCOMPARE(records.size(), 1);
            QCOMPARE(records.front().region.center, region.center);
        });
        AnalysisRegion requested;
        requested.shape = AnalysisRegionShape::Rectangle;
        requested.center = QPointF(43.5, 27.25);
        requested.width = 18.5;
        requested.height = 11.25;
        requested.angle = -37.0;
        const auto result = controller.createRegion(requested);
        QVERIFY(result.record);
        QCOMPARE(notifications.size(), 1);
        const auto& notified = notifications.front();
        QCOMPARE(notified.id, result.record->region.id);
        QCOMPARE(notified.center, requested.center);
        QCOMPARE(notified.width, requested.width);
        QCOMPARE(notified.height, requested.height);
        QCOMPARE(notified.angle, requested.angle);
    }
    void activeRoiTracksHighlightRatherThanHoverAndCannotRestoreRemovedGeometry()
    {
        QGraphicsScene scene; QGraphicsView view(&scene); QWidget menuParent;
        LineProfileOverlayController controller(&scene, &view, &menuParent);
        controller.setImageSize(QSize(20, 10));
        AnalysisRegion line; line.shape = AnalysisRegionShape::Line; line.line = QLine(1, 1, 8, 8);
        const auto first = controller.createRegion(line); QVERIFY(first.record);
        const auto second = controller.createRegion(line); QVERIFY(second.record);
        QVERIFY(!controller.activeRegion());
        controller.setActiveRegion(first.record->region.id);
        QCOMPARE(controller.activeRegion()->id, first.record->id);
        controller.updatePreview(QPointF(8, 8));
        QCOMPARE(controller.activeRegion()->id, first.record->id);
        const auto renamed = controller.renameRegion(first.record->id, "Selected"); QVERIFY(renamed.record);
        QCOMPARE(controller.activeRegion()->name, QString("Selected"));
        QCOMPARE(controller.activeRegion()->revision, renamed.record->revision);
        QCOMPARE(controller.removeRegion(first.record->id).error, RoiError::None);
        QVERIFY(!controller.activeRegion());
        controller.setActiveRegion(first.record->region.id); QVERIFY(!controller.activeRegion());
        controller.setActiveRegion(second.record->region.id); QVERIFY(controller.activeRegion());
        controller.setActiveRegion(0); QVERIFY(!controller.activeRegion());
    }

    void activeRoiIsExclusiveAcrossGridSourcesAndClearReachesAllPages()
    {
        MultiSourceImageBackend backend;
        backend.setSources({{"a", "A"}, {"b", "B"}});
        const auto pixels = makeSolidRgba32(20, 10, 0, 0, 0);
        backend.setImage(publishedImage(pixels), "a", "A");
        backend.setImage(publishedImage(pixels), "b", "B");
        backend.setSourceLayout(GraphicsSourceLayout::Grid);
        const auto widgets = backend.findChildren<ImageViewWidget*>();
        QVector<ImageViewWidget*> populated;
        AnalysisRegion line; line.shape = AnalysisRegionShape::Line; line.line = QLine(1, 1, 8, 8);
        for (auto* widget : widgets) if (widget->createAnalysisRegion(line).record) populated.append(widget);
        QCOMPARE(populated.size(), 2);
        backend.setActiveAnalysisRegion({"a", 1});
        const auto activeCount = [&] { int count = 0; for (auto* widget : populated) if (widget->activeAnalysisRegion()) ++count; return count; };
        QCOMPARE(activeCount(), 1);
        backend.setActiveAnalysisRegion({"b", 1}); QCOMPARE(activeCount(), 1);
        backend.setActiveAnalysisRegion({}); QCOMPARE(activeCount(), 0);
        backend.setActiveAnalysisRegion({"missing", 1}); QCOMPARE(activeCount(), 0);
    }

    void activeRoiResolvesTheEmptyDefaultPageIdentity()
    {
        MultiSourceImageBackend backend;
        backend.setImage(publishedImage(makeSolidRgba32(20, 10, 0, 0, 0)));
        backend.setSourceLayout(GraphicsSourceLayout::Grid);
        AnalysisRegion line; line.shape = AnalysisRegionShape::Line; line.line = QLine(1, 1, 8, 8);
        const auto made = backend.widget()->createAnalysisRegion(line); QVERIFY(made.record);
        backend.setActiveAnalysisRegion({"", made.record->region.id});
        QVERIFY(backend.widget()->activeAnalysisRegion());
        QCOMPARE(backend.widget()->activeAnalysisRegion()->id, made.record->id);
        backend.setActiveAnalysisRegion({}); QVERIFY(!backend.widget()->activeAnalysisRegion());
    }

    void roiReadbackObservesCommittedGeometryWithoutAnalysis()
    {
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        view.resize(800, 600);
        QWidget menuParent;
        LineProfileOverlayController controller(&scene, &view, &menuParent);
        controller.setImageSize(QSize(100, 100));
        int analysisRequests = 0;
        QVector<AnalysisRegion> edits;
        controller.setAnalysisRequestCallback([&](AnalysisRequest) { ++analysisRequests; });
        controller.setRegionChangedCallback([&](AnalysisRegion region) { edits.push_back(region); });
        QVERIFY(selectContextAction(controller, view, QStringLiteral("Rectangle")));
        controller.handleSceneClick(QPointF(20.5, 20.5), Qt::LeftButton);
        controller.handleSceneClick(QPointF(50.5, 50.5), Qt::LeftButton);
        QCOMPARE(edits.size(), 1);
        auto copies = controller.regionGeometry();
        QCOMPARE(copies.size(), 1);
        QCOMPARE(copies.front().id, std::uint64_t(1));
        QCOMPARE(copies.front().center, QPointF(35, 35));
        copies.front().width = 999;
        QCOMPARE(controller.regionGeometry().front().width, 31.0);
        controller.handleSceneClick(QPointF(35.5, 35.5), Qt::LeftButton);
        controller.updatePreview(QPointF(45.5, 40.5));
        controller.handleSceneRelease(Qt::LeftButton);
        QCOMPARE(edits.size(), 2);
        QCOMPARE(edits.back().center, QPointF(45, 40));
        controller.setActiveRegion(1);
        QKeyEvent rotate(QEvent::KeyPress, Qt::Key_BracketRight, Qt::NoModifier);
        QVERIFY(controller.handleKeyPress(&rotate));
        QCOMPARE(edits.size(), 3);
        QCOMPARE(edits.back().angle, 45.0);
        QCOMPARE(controller.regionGeometry().front().angle, 45.0);
        QCOMPARE(analysisRequests, 0);
        QVERIFY(selectContextAction(controller, view, QStringLiteral("Clear ROIs")));
        QVERIFY(controller.regionGeometry().isEmpty());
    }

    void scalarDisplayWindowRefreshesPixelsImmediately()
    {
        GraphicsFrameAssembler builder;
        auto values = std::make_shared<std::vector<float>>(std::initializer_list<float>{-10,0,10,std::numeric_limits<float>::quiet_NaN()});
        const auto borrowed = builder.borrow<std::uint8_t>(
            values, reinterpret_cast<const std::uint8_t*>(values->data()), 16U, GraphicsBorrow::Immutable).value();
        ImageSamples image;
        image.width=4;image.height=1;image.stride=16;image.format=GraphicsPixelFormat::Mono32f;
        image.addTo(builder, borrowed, "image");
        const auto handle = imageHandle(std::move(builder).publish().value(), 0U);
        ImageViewBackend backend; backend.resize(400,200); backend.show(); backend.setImage(handle);
        QTRY_COMPARE(backend.widget()->image().pixelColor(0,0).red(),0);
        QTRY_COMPARE(backend.widget()->image().pixelColor(2,0).red(),255);
        GraphicsDisplayOptions options;options.imageScalarAutoRange=false;
        options.imageScalarMinimum=-20;options.imageScalarMaximum=20;backend.setDisplayOptions(options);
        QTRY_COMPARE(backend.widget()->image().pixelColor(0,0).red(),64);
        QTRY_COMPARE(backend.widget()->image().pixelColor(2,0).red(),191);
        options.imageScalarAutoRange=true;backend.setDisplayOptions(options);
        QTRY_COMPARE(backend.widget()->image().pixelColor(0,0).red(),0);
        QTRY_COMPARE(backend.widget()->image().pixelColor(2,0).red(),255);
        QCOMPARE((*values)[0],-10.0F);
    }

      void externalRoiCommandsShareGeometryAndPreserveIdentities()
      {
          QGraphicsScene scene;
          QGraphicsView view(&scene);
          LineProfileOverlayController controller(&scene, &view, &view);
          controller.setImageSize(QSize(20, 10));
          int analyses = 0, removals = 0;
          QVector<AnalysisRegion> edits;
          controller.setAnalysisRequestCallback([&](AnalysisRequest) { ++analyses; });
          controller.setRegionChangedCallback([&](AnalysisRegion region) { edits.append(region); });
          controller.setRegionRemovedCallback([&](std::uint64_t) { ++removals; });
          AnalysisRegion line; line.shape = AnalysisRegionShape::Line; line.line = QLine(QPoint(1, 2), QPoint(18, 8));
          const auto created = controller.createRegion(line); QCOMPARE(created.error, RoiError::None); QVERIFY(created.record);
          const auto original = *created.record; QCOMPARE(original.region.line, line.line);
          QCOMPARE(analyses, 0); QCOMPARE(controller.regions().size(), 1);
          line.line.setP2(QPoint(19, 9));
          const auto editsBeforeUpdate = edits.size();
          const auto changed = controller.updateRegion(original.id, line, original.revision);
          QCOMPARE(changed.error, RoiError::None); QVERIFY(changed.record->revision > original.revision);
          QCOMPARE(edits.size(), editsBeforeUpdate + 1);
          QCOMPARE(edits.back().line, line.line);
          QCOMPARE(controller.updateRegion(original.id, line, original.revision).error, RoiError::Conflict);
          line.line.setP2(QPoint(20, 9));
          QCOMPARE(controller.updateRegion(original.id, line).error, RoiError::InvalidArgument);
          QCOMPARE(edits.size(), editsBeforeUpdate + 1);
          QCOMPARE(controller.regions().first().region.line.p2(), QPoint(19, 9));
          const auto renamed = controller.renameRegion(original.id, "inspection", changed.record->revision);
          QCOMPARE(renamed.error, RoiError::None); QCOMPARE(renamed.record->name, "inspection");
          QVERIFY(renamed.record->revision > changed.record->revision);
          QCOMPARE(controller.renameRegion(original.id, "invalid\nname").error, RoiError::InvalidArgument);
          AnalysisRegion rectangle; rectangle.shape = AnalysisRegionShape::Rectangle; rectangle.center = QPointF(10, 5);
          rectangle.width = 6; rectangle.height = 4; rectangle.angle = 45;
          const auto area = controller.createRegion(rectangle); QCOMPARE(area.error, RoiError::None);
          QCOMPARE(area.record->region.angle, 45.0); QCOMPARE(controller.regions().size(), 2); QCOMPARE(analyses, 0);
          rectangle.width = 21; QCOMPARE(controller.createRegion(rectangle).error, RoiError::InvalidArgument);
          QCOMPARE(controller.removeRegion(original.id, changed.record->revision).error, RoiError::Conflict);
          QCOMPARE(controller.removeRegion(original.id, renamed.record->revision).error, RoiError::None); QCOMPARE(removals, 1);
          QCOMPARE(controller.removeRegion(original.id).error, RoiError::NotFound);
          controller.setLineFromExternal(original.region.id, QLine(QPoint(0, 0), QPoint(2, 2)));
          QCOMPARE(controller.regions().size(), 1); // A stale analysis edit cannot restore a deleted ROI.
      }
    void nativeFormatTextUsesSourceFormat_data()
    {
        QTest::addColumn<int>("format");
        QTest::addColumn<int>("declaredBits");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<ImageSampleOrder>("packing");

        QTest::newRow("mono8")
            << static_cast<int>(GraphicsPixelFormat::Mono8) << 0 << QStringLiteral("Mono8") << ImageSampleOrder::Packed;
        QTest::newRow("mono10-packed")
            << static_cast<int>(GraphicsPixelFormat::Mono10) << 0 << QStringLiteral("Mono10p") << ImageSampleOrder::Packed;
        QTest::newRow("mono12-packed")
            << static_cast<int>(GraphicsPixelFormat::Mono12) << 0 << QStringLiteral("Mono12p") << ImageSampleOrder::Packed;
        QTest::newRow("mono14-packed")
            << static_cast<int>(GraphicsPixelFormat::Mono14) << 0 << QStringLiteral("Mono14p") << ImageSampleOrder::Packed;
        QTest::newRow("mono12-low-bits")
            << static_cast<int>(GraphicsPixelFormat::Mono12) << 0 << QStringLiteral("Mono12") << ImageSampleOrder::LowBits;
        QTest::newRow("mono12-high-bits")
            << static_cast<int>(GraphicsPixelFormat::Mono12) << 0 << QStringLiteral("Mono 12") << ImageSampleOrder::HighBits;
        QTest::newRow("mono12-packed-pairs")
            << static_cast<int>(GraphicsPixelFormat::Mono12) << 0 << QStringLiteral("Mono12Packed") << ImageSampleOrder::PackedPairs;
        QTest::newRow("mono16")
            << static_cast<int>(GraphicsPixelFormat::Mono16) << 0 << QStringLiteral("Mono16") << ImageSampleOrder::Packed;
        QTest::newRow("mono12-in-16")
            << static_cast<int>(GraphicsPixelFormat::Mono16) << 12 << QStringLiteral("Mono 12") << ImageSampleOrder::Packed;
        QTest::newRow("mono32")
            << static_cast<int>(GraphicsPixelFormat::Mono32) << 0 << QStringLiteral("Mono32") << ImageSampleOrder::Packed;
        QTest::newRow("mono24-in-32")
            << static_cast<int>(GraphicsPixelFormat::Mono32) << 24 << QStringLiteral("Mono 24") << ImageSampleOrder::Packed;
        QTest::newRow("binary")
            << static_cast<int>(GraphicsPixelFormat::Mono1p) << 0 << QStringLiteral("Mono1p") << ImageSampleOrder::Packed;
        QTest::newRow("ycbcr422")
            << static_cast<int>(GraphicsPixelFormat::YCbCr422_8) << 0 << QStringLiteral("YCbCr422_8") << ImageSampleOrder::Packed;
        QTest::newRow("ycbcr422-cbycry")
            << static_cast<int>(GraphicsPixelFormat::YCbCr422_8_CbYCrY) << 0 << QStringLiteral("YCbCr422_8_CbYCrY") << ImageSampleOrder::Packed;
        QTest::newRow("bayer-rg8")
            << static_cast<int>(GraphicsPixelFormat::BayerRG8) << 0 << QStringLiteral("BayerRG8") << ImageSampleOrder::Packed;
        QTest::newRow("bayer-rg10-packed")
            << static_cast<int>(GraphicsPixelFormat::BayerRG10) << 0 << QStringLiteral("BayerRG10p") << ImageSampleOrder::Packed;
        QTest::newRow("bayer-rg12-packed")
            << static_cast<int>(GraphicsPixelFormat::BayerRG12) << 0 << QStringLiteral("BayerRG12p") << ImageSampleOrder::Packed;
        QTest::newRow("bayer-rg14-packed")
            << static_cast<int>(GraphicsPixelFormat::BayerRG14) << 0 << QStringLiteral("BayerRG14p") << ImageSampleOrder::Packed;
        QTest::newRow("bayer-rg16")
            << static_cast<int>(GraphicsPixelFormat::BayerRG16) << 0 << QStringLiteral("BayerRG16") << ImageSampleOrder::Packed;
    }

    void nativeFormatTextUsesSourceFormat()
    {
        QFETCH(int, format);
        QFETCH(int, declaredBits);
        QFETCH(QString, expected);
        QFETCH(ImageSampleOrder, packing);

        for (const bool fit : {true, false})
        {
            ImageViewBackend backend;
            backend.resize(160, 120);
            backend.show();
            backend.widget()->setFitMode(fit);
            ImageSamples image = makeNativeImage(
                static_cast<GraphicsPixelFormat>(format), 640, 480, packing);
            image.significantBits = static_cast<std::uint8_t>(declaredBits);
            backend.setImage(publishedImage(image));

            QTRY_VERIFY(!backend.widget()->image().isNull());
            QCOMPARE(backend.colorViewText(), expected);
        }
    }

    void declaredMonoBitsIgnoreEightBitContainers_data()
    {
        QTest::addColumn<int>("format");
        QTest::addColumn<int>("significantBits");
        QTest::newRow("mono8") << static_cast<int>(GraphicsPixelFormat::Mono8) << 6;
        QTest::newRow("mono32") << static_cast<int>(GraphicsPixelFormat::Mono32) << 12;
        QTest::newRow("binary") << static_cast<int>(GraphicsPixelFormat::Mono1p) << 1;
    }

    // GE-28: these formats decode to Grayscale8. Declared bits must not enable
    // the 16-bit Mono window, which would read each row as quint16 and overrun
    // the converted buffer.
    void declaredMonoBitsIgnoreEightBitContainers()
    {
        QFETCH(int, format);
        QFETCH(int, significantBits);

        for (const bool fit : {true, false})
        {
            ImageViewBackend backend;
            backend.resize(160, 120);
            backend.show();
            backend.widget()->setFitMode(fit);
            ImageSamples image = makeNativeImage(
                static_cast<GraphicsPixelFormat>(format), 64, 48);
            image.significantBits = static_cast<std::uint8_t>(significantBits);
            const auto published = publishedImage(image);
            QVERIFY(published);
            backend.setImage(published);

            QTRY_VERIFY(!backend.widget()->image().isNull());
            const ImageColorView view = backend.colorView();
            QVERIFY(!(view.model == ColorLayerModel::Mono && view.monoSourceBits > 8U));
            QVERIFY(!backend.hasColorLayerView());
        }
    }

    // W1.7: the source width comes from the shared pixel-format table, so a
    // new 16-bit-capable Mono format needs no second whitelist.
    void declaredMonoWidthComesFromFormatTable_data()
    {
        QTest::addColumn<int>("format");
        QTest::addColumn<int>("expectedBits");
        QTest::newRow("mono8") << static_cast<int>(GraphicsPixelFormat::Mono8) << 0;
        QTest::newRow("mono10p") << static_cast<int>(GraphicsPixelFormat::Mono10p) << 10;
        QTest::newRow("mono12p") << static_cast<int>(GraphicsPixelFormat::Mono12p) << 12;
        QTest::newRow("mono14p") << static_cast<int>(GraphicsPixelFormat::Mono14p) << 14;
        QTest::newRow("mono16") << static_cast<int>(GraphicsPixelFormat::Mono16) << 16;
        QTest::newRow("mono32") << static_cast<int>(GraphicsPixelFormat::Mono32) << 0;
        QTest::newRow("binary") << static_cast<int>(GraphicsPixelFormat::Mono1p) << 0;
    }

    void declaredMonoWidthComesFromFormatTable()
    {
        QFETCH(int, format);
        QFETCH(int, expectedBits);

        ImageSamples image = makeNativeImage(
            static_cast<GraphicsPixelFormat>(format), 8, 8);
        const auto windowBits = [](const ImageSamples& source) {
            const auto handle = publishedImage(source);
            if (!handle) return -1;
            const GraphicsImageReader reader(handle);
            const auto plan = ImageDisplayPlan::resolve(reader, {});
            return plan.stage == ImageDisplayPlan::Stage::MonoWindow ? int(plan.monoSourceBits) : 0;
        };
        QCOMPARE(windowBits(image), expectedBits);

        // A format of fewer bits cannot hold 12 of them, so no such image is published.
        image.significantBits = 12U;
        const bool holdsTwelve = expectedBits >= 12 || format == static_cast<int>(GraphicsPixelFormat::Mono32);
        QCOMPARE(windowBits(image), !holdsTwelve ? -1 : expectedBits == 0 ? 0 : 12);
    }

    // GE-47: the backend owns the RangeFrame used for hover and redisplay, so
    // the caller may drop or replace its reference at any time.
    void rangeExportKeepsObservedFirstFrameRange()
    {
        for (const bool emptyFirst : {false, true}) {
            ImageViewBackend backend;
            backend.resize(320, 240); backend.show();
            RangeImageDisplayOptions options;
            options.colorMode = ColorMode::Rainbow;
            options.scalarRangeMode = ScalarRangeMode::FirstFrame;
            backend.setRangeDisplayOptions(options);
            RangeSamples frame;
            frame.lengthUnit = GraphicsLengthUnit::Millimeter;
            frame.width = 2; frame.height = 1;
            frame.zValues = makeSpan(emptyFirst
                ? std::vector<float>(2, std::numeric_limits<float>::quiet_NaN())
                : std::vector<float>{0, 100});
            RangeFrameImageConverter reference;
            (void)reference.convert(publishedRange(frame), RangeFrameChannel::Range, options);
            backend.setRangeFrame(publishedRange(frame), RangeFrameChannel::Range);
            bool presented = false;
            backend.whenPresented([&] { presented = true; });
            QTRY_VERIFY(presented);
            frame.zValues = makeSpan<float>({20, 80});
            const auto expected = reference.convert(publishedRange(frame), RangeFrameChannel::Range, options);
            backend.setRangeFrame(publishedRange(frame), RangeFrameChannel::Range);
            // Export before this tile is ready must use the observed source range,
            // not the previous raster or the empty startup fallback.
            QCOMPARE(backend.renderedSourceImage(), expected);
            presented = false;
            backend.whenPresented([&] { presented = true; });
            QTRY_VERIFY(presented);
            QCOMPARE(backend.renderedSourceImage(), expected);
        }
    }

    void rangeChannelAndEpochChangesDiscardOldMappings()
    {
        ImageViewBackend backend;
        backend.resize(320, 240); backend.show();
        RangeImageDisplayOptions options;
        options.scalarSource = ScalarFieldSource::Scalar;
        options.colorMode = ColorMode::Rainbow;
        options.scalarRangeMode = ScalarRangeMode::FirstFrame;
        backend.setRangeDisplayOptions(options);
        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.width = 2; frame.height = 1;
        frame.zValues = makeSpan<float>({0, 100});
        frame.intensityValues = makeSpan<float>({80, 20});
        RangeFrameImageConverter reference;
        const auto expected = reference.convert(publishedRange(frame), RangeFrameChannel::Intensity, options);
        bool firstTileMatches = false;
        connect(&backend, &ImageViewBackend::nativeTileDisplayedChanged, &backend, [&](bool shown) {
            if (shown) firstTileMatches = backend.widget()->image() == expected;
        });
        backend.setRangeFrame(publishedRange(frame), RangeFrameChannel::Range);
        backend.setRangeFrame(publishedRange(frame), RangeFrameChannel::Intensity);
        bool presented = false;
        backend.whenPresented([&] { presented = true; });
        QTRY_VERIFY(presented);
        QVERIFY(firstTileMatches);
        QCOMPARE(backend.renderedSourceImage(), expected);
        frame.intensityValues = makeSpan<float>({200, 400});
        backend.setRangeFrame(publishedRange(frame), RangeFrameChannel::Intensity);
        backend.resetRangeDisplayState();
        backend.setRangeFrame(publishedRange(frame), RangeFrameChannel::Intensity);
        presented = false;
        backend.whenPresented([&] { presented = true; });
        QTRY_VERIFY(presented);
        reference.resetPinnedRange();
        QCOMPARE(backend.renderedSourceImage(), reference.convert(publishedRange(frame), RangeFrameChannel::Intensity, options));
    }

    void rangePresentationWaitsForViewportConversion()
    {
        ImageViewBackend backend;
        backend.resize(320, 240);
        backend.show();
        QCoreApplication::processEvents();
        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.width = 2048; frame.height = 1024;
        frame.zValues = makeSpan<float>(std::vector<float>(2048U * 1024U, 5.0F));
        GraphicsRangeHandle root = publishedRange(frame);
        const GraphicsAllocationLifeRef observed =
            samplesOf(root.frame(), root->z.samples).allocation()->life();
        backend.setRangeFrame(std::move(root), RangeFrameChannel::Range);
        bool presented = false;
        backend.whenPresented([&] { presented = true; });
        QVERIFY(!presented);
        QTRY_VERIFY_WITH_TIMEOUT(presented, graphics_test::hangLimitMs);
        QVERIFY(backend.nativeTileDisplayed());
        const auto fit = backend.widget()->image();
        QVERIFY(fit.width() < 2048);
        QVERIFY(fit.height() < 1024);
        backend.widget()->setZoomFactor(4);
        presented = false;
        backend.whenPresented([&] { presented = true; });
        QTRY_VERIFY_WITH_TIMEOUT(presented, graphics_test::hangLimitMs);
        const auto rect = backend.displayedNativeTileRect();
        QVERIFY(rect.contains(backend.widget()->visibleLogicalRect()));
        QVERIFY(backend.widget()->image().width() <= rect.width());
        QVERIFY(backend.widget()->image().height() <= rect.height());
        backend.clearData();
        QTRY_VERIFY(!observed.alive());
    }

    void clearDataRunsWaitersAfterResetSoReinstallSurvives()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(
            publishedImage(makeSolidRgba32(800, 600, 10, 20, 30, kRgbx32)));
        QVERIFY(backend.conversionBusy());

        bool sawClearedBackend = false;
        int completions = 0;
        const ImageSamples reinstall =
            makeSolidRgba32(64, 48, 200, 40, 50, kRgbx32);
        backend.whenPresented([&]
        {
            ++completions;
            // A waiter that runs because of a mutation must observe the mutation's result.
            sawClearedBackend = !backend.hasDisplayableImage()
                && !backend.analysisSourceNativeImage()
                && !backend.analysisRangeChannel().has_value();
            backend.setImage(publishedImage(reinstall));
        });

        backend.clearData();

        QCOMPARE(completions, 1);
        QVERIFY2(sawClearedBackend, "clearData ran its waiter before the reset finished");
        QVERIFY(backend.analysisSourceNativeImage());
        QCOMPARE(backend.analysisSourceNativeImage()->width, 64);
        QTRY_VERIFY(backend.nativeTileDisplayed());
        QCOMPARE(backend.widget()->image().pixelColor(0, 0), QColor(200, 40, 50));
        QTest::qWait(20);
        QCOMPARE(completions, 1);
    }

    void setImageRunsWaitersAfterReplacementSoNewestPayloadWins()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(
            publishedImage(makeSolidRgba32(800, 600, 10, 20, 30, kRgbx32)));
        QVERIFY(backend.conversionBusy());

        int completions = 0;
        const ImageSamples older =
            makeSolidRgba32(800, 600, 80, 90, 100, kRgbx32);
        const ImageSamples newest =
            makeSolidRgba32(64, 48, 200, 40, 50, kRgbx32);
        backend.whenPresented([&]
        {
            ++completions;
            backend.setImage(publishedImage(newest));
        });

        backend.setImage(publishedImage(older));

        QCOMPARE(completions, 1);
        QVERIFY(backend.analysisSourceNativeImage());
        QCOMPARE(backend.analysisSourceNativeImage()->width, 64);
        QTRY_VERIFY(backend.nativeTileDisplayed());
        QCOMPARE(backend.widget()->image().pixelColor(0, 0), QColor(200, 40, 50));
        QTest::qWait(20);
        QCOMPARE(completions, 1);
    }

    void setRangeFrameRunsWaitersAfterReplacementSoNewestPayloadWins()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        RangeSamples initial;
        initial.lengthUnit = GraphicsLengthUnit::Millimeter;
        initial.width = 800;
        initial.height = 600;
        initial.zValues = makeSpan<float>(std::vector<float>(800U * 600U, 10.0F));
        backend.setRangeFrame(publishedRange(initial), RangeFrameChannel::Range);
        QVERIFY(backend.conversionBusy());

        int completions = 0;
        const ImageSamples newest =
            makeSolidRgba32(64, 48, 200, 40, 50, kRgbx32);
        backend.whenPresented([&]
        {
            ++completions;
            backend.setImage(publishedImage(newest));
        });

        RangeSamples replacement;
        replacement.lengthUnit = GraphicsLengthUnit::Millimeter;
        replacement.width = 640;
        replacement.height = 480;
        replacement.zValues = makeSpan<float>(std::vector<float>(640U * 480U, 20.0F));
        backend.setRangeFrame(publishedRange(replacement), RangeFrameChannel::Intensity);

        QCOMPARE(completions, 1);
        QVERIFY(backend.analysisSourceNativeImage());
        QCOMPARE(backend.analysisSourceNativeImage()->width, 64);
        QVERIFY(!backend.analysisRangeChannel().has_value());
        QTRY_VERIFY(backend.nativeTileDisplayed());
        QCOMPARE(backend.widget()->image().pixelColor(0, 0), QColor(200, 40, 50));
    }

    void throwingWaiterKeepsLaterBatchQueuedForNextDrain()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(
            publishedImage(makeSolidRgba32(800, 600, 10, 20, 30, kRgbx32)));
        QVERIFY(backend.conversionBusy());

        int throwingCompletions = 0;
        QString laterOrder;
        backend.whenPresented([&]
        {
            ++throwingCompletions;
            throw std::runtime_error("waiter failed");
        });
        backend.whenPresented([&laterOrder] { laterOrder += QLatin1Char('b'); });
        backend.whenPresented([&laterOrder] { laterOrder += QLatin1Char('c'); });

        QVERIFY_THROWS_EXCEPTION(std::runtime_error, backend.clearData());

        QCOMPARE(throwingCompletions, 1);
        QVERIFY(laterOrder.isEmpty());
        QVERIFY(!backend.hasDisplayableImage());
        QVERIFY(!backend.analysisSourceNativeImage());
        QVERIFY(!backend.analysisRangeChannel().has_value());

        // The remaining batch survives the failed drain and runs once, in order, on the next
        // settled mutation.
        backend.clearData();
        QCOMPARE(laterOrder, QStringLiteral("bc"));
        QTest::qWait(20);
        QCOMPARE(laterOrder, QStringLiteral("bc"));
    }

    void waiterThatDestroysBackendThenThrowsLeavesOnlyItselfCompleted()
    {
        auto backend = std::make_unique<ImageViewBackend>();
        prepareManualZoomView(*backend);
        backend->setImage(
            publishedImage(makeSolidRgba32(800, 600, 10, 20, 30, kRgbx32)));
        QVERIFY(backend->conversionBusy());

        int throwingCompletions = 0;
        int laterCompletions = 0;
        ImageViewBackend* const raw = backend.release();
        raw->whenPresented([raw, &throwingCompletions]
        {
            ++throwingCompletions;
            delete raw;
            throw std::runtime_error("waiter failed after destroying its backend");
        });
        raw->whenPresented([&laterCompletions] { ++laterCompletions; });

        // The exception must survive the destroyed backend without touching it or running
        // the remaining batch. Run this under ASan to catch a missing destruction guard.
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, raw->clearData());

        QCOMPARE(throwingCompletions, 1);
        QCOMPARE(laterCompletions, 0);
    }

    void mutationBodyExceptionKeepsTakenWaitersQueuedAheadOfLaterRegistrations()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(
            publishedImage(makeSolidRgba32(800, 600, 10, 20, 30, kRgbx32)));
        QVERIFY(backend.conversionBusy());

        QString order;
        backend.whenPresented([&order] { order += QLatin1Char('a'); });
        backend.whenPresented([&order] { order += QLatin1Char('b'); });
        backend.whenPresented([&order] { order += QLatin1Char('c'); });

        // Clearing an empty widget emits zoomChanged(0) from inside the mutation body.
        // Throwing from a direct slot exits the body by exception after the guard took
        // the batch, without involving a presentation waiter.
        bool throwOnce = true;
        const auto hook = QObject::connect(
            backend.widget(),
            &ImageViewWidget::zoomChanged,
            backend.widget(),
            [&throwOnce](qreal zoom)
            {
                if (throwOnce && zoom == 0.0)
                {
                    throwOnce = false;
                    throw std::runtime_error("mutation body failed");
                }
            },
            Qt::DirectConnection);

        QVERIFY_THROWS_EXCEPTION(std::runtime_error, backend.clearData());
        QObject::disconnect(hook);

        // Unwinding must not run waiters over a partially mutated backend.
        QVERIFY(order.isEmpty());

        backend.whenPresented([&order] { order += QLatin1Char('d'); });

        // The taken batch stays ahead of the later registration and drains once, in order.
        backend.clearData();
        QCOMPARE(order, QStringLiteral("abcd"));
        QTest::qWait(20);
        QCOMPARE(order, QStringLiteral("abcd"));
    }

    void mutationBodyRegistrationKeepsTakenWaitersQueuedAhead()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(
            publishedImage(makeSolidRgba32(800, 600, 10, 20, 30, kRgbx32)));
        QVERIFY(backend.conversionBusy());

        QString order;
        backend.whenPresented([&order] { order += QLatin1Char('a'); });
        backend.whenPresented([&order] { order += QLatin1Char('b'); });
        backend.whenPresented([&order] { order += QLatin1Char('c'); });

        // A waiter registered from inside the throwing mutation body lands on the backend
        // queue, so unwinding must restore the taken batch ahead of it through the
        // non-empty insertion branch instead of appending it after.
        bool throwOnce = true;
        bool registeredOnBackendQueue = false;
        const auto hook = QObject::connect(
            backend.widget(),
            &ImageViewWidget::zoomChanged,
            backend.widget(),
            [&](qreal zoom)
            {
                if (!throwOnce || zoom != 0.0)
                {
                    return;
                }
                throwOnce = false;
                // A live conversion keeps the scheduler busy so whenPresented() queues on
                // the backend rather than running on the widget.
                backend.setImage(
                    publishedImage(makeSolidRgba32(1200, 900, 40, 50, 60, kRgbx32)));
                registeredOnBackendQueue = backend.conversionBusy();
                backend.whenPresented([&order] { order += QLatin1Char('X'); });
                throw std::runtime_error("mutation body failed");
            },
            Qt::DirectConnection);

        QVERIFY_THROWS_EXCEPTION(std::runtime_error, backend.clearData());
        QObject::disconnect(hook);
        QVERIFY(registeredOnBackendQueue);
        QVERIFY(order.isEmpty());

        backend.whenPresented([&order] { order += QLatin1Char('d'); });

        // The taken batch stays ahead of both the in-body and the later registration.
        backend.clearData();
        QCOMPARE(order, QStringLiteral("abcXd"));
        QTest::qWait(20);
        QCOMPARE(order, QStringLiteral("abcXd"));
    }

    void multiplePresentationWaitersCompleteInRegistrationOrder()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(
            publishedImage(makeSolidRgba32(800, 600, 10, 20, 30, kRgbx32)));
        QVERIFY(backend.conversionBusy());

        QString order;
        backend.whenPresented([&order] { order += QLatin1Char('a'); });
        backend.whenPresented([&order] { order += QLatin1Char('b'); });
        backend.whenPresented([&order] { order += QLatin1Char('c'); });

        backend.clearData();

        QCOMPARE(order, QStringLiteral("abc"));
        QTest::qWait(20);
        QCOMPARE(order, QStringLiteral("abc"));
    }

    void rangeFrameOwnershipOutlivesCallerReference()
    {
        ImageViewBackend backend;
        backend.resize(160, 120);
        backend.show();
        RangeSamples source;
        source.lengthUnit = GraphicsLengthUnit::Millimeter;
        source.width = 2;
        source.height = 1;
        source.zValues = makeSpan<float>({1.0F, 2.0F});
        GraphicsRangeHandle handle = publishedRange(source);
        const GraphicsAllocationLifeRef observed =
            samplesOf(handle.frame(), handle->z.samples).allocation()->life();
        backend.setRangeFrame(std::move(handle), RangeFrameChannel::Range);
        QVERIFY(observed.alive());

        backend.setRangeDisplayOptions(RangeImageDisplayOptions{});
        QTRY_VERIFY(!backend.widget()->image().isNull());
        QCOMPARE(backend.analysisRangeChannel(),
                 std::optional<RangeFrameChannel>(RangeFrameChannel::Range));

        backend.clearData();
        QVERIFY(!observed.alive());
    }

    // GE-47: adding sources reallocates the multi-source entry vector and
    // retyping a range source resets its retained frame. Neither may leave a
    // backend reading a moved or destroyed RangeFrame.
    void multiSourceRangeSurvivesSourceGrowthAndRetype()
    {
        MultiSourceImageBackend backend;
        backend.resize(320, 240);
        backend.show();
        backend.setSourceLayout(GraphicsSourceLayout::Tabs);
        RangeSamples range;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.width = 8;
        range.height = 8;
        range.zValues = makeSpan<float>(std::vector<float>(64U, 1.0F));
        const GraphicsRangeHandle rangeHandle = publishedRange(std::move(range));
        backend.setRangeFrame(rangeHandle, RangeFrameChannel::Range,
                              QStringLiteral("a"), QStringLiteral("A"));
        QTRY_VERIFY(backend.hasDisplayableImage());
        QTest::qWait(50);

        for (int index = 0; index < 32; ++index)
        {
            backend.setRangeFrame(rangeHandle, RangeFrameChannel::Range,
                                  QStringLiteral("s%1").arg(index),
                                  QStringLiteral("S%1").arg(index));
        }
        backend.setRangeDisplayOptions(RangeImageDisplayOptions{});
        QVERIFY(backend.analysisRangeChannel().has_value());

        backend.setImage(publishedImage(makeNativeImage(GraphicsPixelFormat::Mono8, 8, 8)),
                         QStringLiteral("a"), QStringLiteral("A"));
        backend.setRangeDisplayOptions(RangeImageDisplayOptions{});
        QTRY_VERIFY(backend.analysisSourceNativeImage());
    }

    void rgba32ChannelSubsetUsesNativeTile()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);

        const auto source = makeSolidRgba32(64, 48, 200, 40, 80);
        const auto sourceHandle = publishedImage(source);
        backend.setImage(sourceHandle);
        QCOMPARE(backend.widget()->image().constBits(), GraphicsImageReader(sourceHandle).data());

        backend.setColorView({ColorLayerModel::RGB, 0x01U});
        QTRY_VERIFY(!backend.widget()->image().isNull());
        QTRY_COMPARE(backend.widget()->image().pixelColor(0, 0).green(), 0);
        const QColor color = backend.widget()->image().pixelColor(0, 0);
        QCOMPARE(color.red(), 200);
        QCOMPARE(color.blue(), 0);
        QVERIFY(backend.nativeTileDisplayed());
        backend.setColorView({ColorLayerModel::RGB, 0x07U});
        QTRY_VERIFY(!backend.nativeTileDisplayed());
        QCOMPARE(backend.widget()->image().pixelColor(0, 0), QColor(200, 40, 80));

        auto& scheduler = backend.m_tileScheduler;
        QSemaphore entered, release;
        scheduler.m_pool.start([&] { entered.release(); release.acquire(); });
        const auto unblock = qScopeGuard([&] { release.release(); scheduler.m_pool.waitForDone(); });
        QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
        backend.setColorView({ColorLayerModel::RGB, 0x01U});
        QVERIFY(backend.conversionBusy());
        backend.setColorView({ColorLayerModel::RGB, 0x07U});
        release.release();
        QTRY_VERIFY(!backend.conversionBusy());
        QVERIFY(!backend.nativeTileDisplayed());
        QCOMPARE(backend.widget()->image().pixelColor(0, 0), QColor(200, 40, 80));
    }

    void bayerChannelMaskIsStoredDuringConversion()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);

        ImageSamples source = makeBayerImage(32, 32);
        for (std::size_t index = 0; index < source.bytes.size(); ++index)
        {
            source.bytes[index] = 0xFF;
        }
        backend.setImage(publishedImage(source));
        backend.setColorView({ColorLayerModel::RGB, 0x01U});

        QTRY_VERIFY(!backend.widget()->image().isNull());
        QTRY_COMPARE(backend.widget()->image().pixelColor(0, 0).green(), 0);
        const QColor color = backend.widget()->image().pixelColor(0, 0);
        QCOMPARE(color.red(), 255);
        QCOMPARE(color.blue(), 0);
        QCOMPARE(backend.widget()->image().format(), QImage::Format_RGB888);
    }

    void sourceGeometryChangeResetsTiledSceneBounds()
    {
        ImageViewBackend backend;
        backend.resize(640, 480);
        backend.show();
        backend.widget()->setFitMode(false);

        backend.setImage(publishedImage(makeBayerImage(640, 480)));
        const QSize nextSize(100, 80);
        backend.setImage(publishedImage(makeBayerImage(nextSize.width(), nextSize.height())));

        const QRect visible = backend.widget()->visibleLogicalRect();
        QVERIFY(visible.isValid());
        QVERIFY(visible.width() <= nextSize.width());
        QVERIFY(visible.height() <= nextSize.height());
    }

    void nativeTileCoversPartialViewportPixels_data()
    {
        QTest::addColumn<double>("zoom");
        QTest::addColumn<double>("aspect");
        QTest::addColumn<QSize>("size");
        for (const double zoom : {1.0, 1.25, 2.0, 3.7, 8.0, 64.0})
            for (const double aspect : {1.0, 1.37})
                for (const QSize size : {QSize(160, 120), QSize(161, 121), QSize(128, 128)})
                    QTest::newRow(qPrintable(QStringLiteral("%1x-aspect%2-%3x%4")
                        .arg(zoom).arg(aspect).arg(size.width()).arg(size.height())))
                        << zoom << aspect << size;
    }

    void nativeTileCoversPartialViewportPixels()
    {
        QFETCH(double, zoom);
        QFETCH(double, aspect);
        QFETCH(QSize, size);
        ImageViewBackend backend;
        backend.resize(size);
        backend.show();
        backend.widget()->setFitMode(false);
        // The dark fixture keeps white 64x pixel-label glyphs in view. Exposure is
        // detected with a sentinel background that no fixture, label or grid produces.
        backend.setImage(publishedImage(makeSolidRgba32(1024, 1024, 30, 60, 90, kRgbx32)));
        QTRY_VERIFY(backend.nativeTileDisplayed());
        backend.widget()->setPixelAspectRatio(aspect);
        backend.widget()->setZoomFactor(zoom);
        // #872 D: one representative row carries the effective-DPR evidence in
        // a fresh scale process; the other rows keep their logical coverage.
        // Tile storage stays capped at the aligned source extent (one sample
        // per source pixel), so no DPR growth is expected there; the exported
        // logical transform must stay independent of DPR.
        const auto expectedDpr = expectedDevicePixelRatio();
        QVERIFY2(expectedDpr.error.isEmpty(), qPrintable(expectedDpr.error));
        const bool representativeDprRow =
            QTest::currentDataTag() == QLatin1String("8x-aspect1.37-161x121");
        bool representativeDprDiagPrinted = false;
        if (expectedDpr.requested && representativeDprRow)
        {
            const qreal widgetDpr = backend.widget()->devicePixelRatioF();
            QVERIFY2(qAbs(widgetDpr - expectedDpr.value) < 0.01,
                     qPrintable(QStringLiteral("widget DPR %1 != expected %2")
                                    .arg(widgetDpr).arg(expectedDpr.value)));
            const auto viewport = backend.widget()->viewportState();
            QVERIFY2(std::abs(viewport.zoomPercent - zoom * 100.0) < 0.01,
                     qPrintable(QStringLiteral("logical zoomPercent %1 != independent %2")
                                    .arg(viewport.zoomPercent).arg(zoom * 100.0)));
            // Row-major exported transform (m11,m21,m31 / m12,m22,m32 / ...):
            // source delta (2,1) maps to logical viewport delta
            // (2*zoom, 1*zoom*aspect), independent of DPR.
            const auto& toViewport = viewport.sourceToViewport;
            const auto& toSource = viewport.viewportToSource;
            QVERIFY2(std::abs(toViewport[0] - zoom) < 0.01
                         && std::abs(toViewport[4] - zoom * aspect) < 0.01
                         && std::abs(toViewport[1]) < 0.01 && std::abs(toViewport[3]) < 0.01,
                     qPrintable(QStringLiteral("sourceToViewport diag/scale (%1,%2,%3,%4) != independent zoom %5 aspect %6")
                                    .arg(toViewport[0]).arg(toViewport[1]).arg(toViewport[3]).arg(toViewport[4])
                                    .arg(zoom).arg(aspect)));
            const double mappedDeltaX = toViewport[0] * 2.0 + toViewport[3] * 1.0;
            const double mappedDeltaY = toViewport[1] * 2.0 + toViewport[4] * 1.0;
            QVERIFY2(std::abs(mappedDeltaX - 2.0 * zoom) < 0.01
                         && std::abs(mappedDeltaY - zoom * aspect) < 0.01,
                     qPrintable(QStringLiteral("source delta (2,1) mapped to (%1,%2), expected (%3,%4)")
                                    .arg(mappedDeltaX).arg(mappedDeltaY)
                                    .arg(2.0 * zoom).arg(zoom * aspect)));
            const double inverseDeltaX = toSource[0] * (2.0 * zoom) + toSource[3] * (zoom * aspect);
            const double inverseDeltaY = toSource[1] * (2.0 * zoom) + toSource[4] * (zoom * aspect);
            QVERIFY2(std::abs(inverseDeltaX - 2.0) < 0.01 && std::abs(inverseDeltaY - 1.0) < 0.01,
                     qPrintable(QStringLiteral("viewport delta (%1,%2) inverted to (%3,%4), expected (2,1)")
                                    .arg(2.0 * zoom).arg(zoom * aspect)
                                    .arg(inverseDeltaX).arg(inverseDeltaY)));
            const QSize renderedBacking = backend.widget()->grab().size();
            const QSize logicalWidgetSize = backend.widget()->size();
            QVERIFY2(qAbs(renderedBacking.width() - logicalWidgetSize.width() * expectedDpr.value) <= 1.0
                         && qAbs(renderedBacking.height() - logicalWidgetSize.height() * expectedDpr.value) <= 1.0,
                     qPrintable(QStringLiteral("rendered backing %1x%2 != logical %3x%4 at DPR %5")
                                    .arg(renderedBacking.width()).arg(renderedBacking.height())
                                    .arg(logicalWidgetSize.width()).arg(logicalWidgetSize.height())
                                    .arg(expectedDpr.value)));
            qInfo("nativeTile DPR evidence (row %s): expected %f, widget DPR %f, zoomPercent %f, "
                  "source delta (2,1) -> (%f,%f), rendered backing %dx%d, logical widget %dx%d",
                  QTest::currentDataTag(), expectedDpr.value, widgetDpr, viewport.zoomPercent,
                  mappedDeltaX, mappedDeltaY,
                  renderedBacking.width(), renderedBacking.height(),
                  logicalWidgetSize.width(), logicalWidgetSize.height());
        }
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view != nullptr);
        const QColor exposedBackground(255, 0, 255);
        view->setBackgroundBrush(exposedBackground);

        for (const QPointF center : {QPointF(500.15, 510.85), QPointF(501.85, 509.15),
                                     QPointF(0, 0), QPointF(1024, 1024)})
        {
            QVERIFY(backend.widget()->setViewportCenter(center));
            const auto exposedPixels = [&]()
            {
                return view->viewportTransform().inverted()
                    .mapRect(QRectF(view->viewport()->rect())).toAlignedRect()
                    .intersected(QRect(0, 0, 1024, 1024));
            };
            QTRY_VERIFY2(backend.displayedNativeTileRect().contains(exposedPixels()),
                qPrintable(QStringLiteral("Tile %1,%2 %3x%4 misses viewport %5,%6 %7x%8")
                    .arg(backend.displayedNativeTileRect().x()).arg(backend.displayedNativeTileRect().y())
                    .arg(backend.displayedNativeTileRect().width()).arg(backend.displayedNativeTileRect().height())
                    .arg(exposedPixels().x()).arg(exposedPixels().y())
                    .arg(exposedPixels().width()).arg(exposedPixels().height())));

            if (expectedDpr.requested && representativeDprRow)
            {
                // Independent logical mapping: the exposed source rect has the
                // viewport logical size unprojected by (zoom, zoom*aspect),
                // with its origin bounded so the full extent stays inside the
                // 1024x1024 source at edge centers (interior centers remain
                // centered), within one source pixel of alignment.
                const QRect viewportRect = view->viewport()->rect();
                const double fullWidth = viewportRect.width() / zoom;
                const double fullHeight = viewportRect.height() / (zoom * aspect);
                const double expectedX = std::min(std::max(center.x() - fullWidth / 2.0, 0.0),
                                                  std::max(0.0, 1024.0 - fullWidth));
                const double expectedY = std::min(std::max(center.y() - fullHeight / 2.0, 0.0),
                                                  std::max(0.0, 1024.0 - fullHeight));
                const QRect expectedExposed =
                    QRectF(expectedX, expectedY, fullWidth, fullHeight)
                        .toAlignedRect()
                        .intersected(QRect(0, 0, 1024, 1024));
                const QRect actualExposed = exposedPixels();
                QVERIFY2(std::abs(actualExposed.x() - expectedExposed.x()) <= 1
                             && std::abs(actualExposed.y() - expectedExposed.y()) <= 1
                             && std::abs(actualExposed.width() - expectedExposed.width()) <= 1
                             && std::abs(actualExposed.height() - expectedExposed.height()) <= 1,
                         qPrintable(QStringLiteral("exposed source rect (%1,%2 %3x%4) != independent (%5,%6 %7x%8) at zoom %9 aspect %10")
                                        .arg(actualExposed.x()).arg(actualExposed.y())
                                        .arg(actualExposed.width()).arg(actualExposed.height())
                                        .arg(expectedExposed.x()).arg(expectedExposed.y())
                                        .arg(expectedExposed.width()).arg(expectedExposed.height())
                                        .arg(zoom).arg(aspect)));
                // Capped tile storage: after the tile sync above, the displayed
                // tile raster equals the aligned source extent at any DPR.
                QTRY_COMPARE(backend.widget()->image().size(),
                             backend.displayedNativeTileRect().size());
                if (!representativeDprDiagPrinted)
                {
                    representativeDprDiagPrinted = true;
                    qInfo("nativeTile capped tile evidence (row %s): center (%f,%f), exposed %dx%d at (%d,%d), "
                          "tile rect %dx%d at (%d,%d), backing image %dx%d, DPR %f",
                          QTest::currentDataTag(), center.x(), center.y(),
                          actualExposed.width(), actualExposed.height(),
                          actualExposed.x(), actualExposed.y(),
                          backend.displayedNativeTileRect().width(),
                          backend.displayedNativeTileRect().height(),
                          backend.displayedNativeTileRect().x(),
                          backend.displayedNativeTileRect().y(),
                          backend.widget()->image().width(), backend.widget()->image().height(),
                          expectedDpr.value);
                }
            }

            // Render the actual view, including its clip at fractional source cells.
            QImage rendered(view->viewport()->size(), QImage::Format_RGB32);
            rendered.fill(exposedBackground);
            QPainter painter(&rendered);
            view->render(&painter);
            painter.end();
            const std::array<QPoint, 4> edgePoints{QPoint(0, rendered.height() / 3),
                                                   QPoint(rendered.width() - 1, rendered.height() / 3),
                                                   QPoint(rendered.width() / 3, 0),
                                                   QPoint(rendered.width() / 3, rendered.height() - 1)};
            for (const QPoint point : edgePoints)
                QVERIFY2(rendered.pixelColor(point) != exposedBackground,
                         "An image-covered viewport edge must not expose the background.");

            // Positive control: hide only the image item, which also paints labels and grid.
            // A changed view background or any other item painted at these points, such as
            // an underlay, then fails here instead of making the inequality above vacuous.
            QGraphicsItem* imageItem = nullptr;
            for (auto* item : view->scene()->items())
                if (item->type() == QGraphicsItem::UserType
                    && item->sceneBoundingRect() == QRectF(0, 0, 1024, 1024))
                {
                    QVERIFY2(!imageItem, "The view must contain exactly one image item.");
                    imageItem = item;
                }
            QVERIFY(imageItem && imageItem->isVisible());
            imageItem->setVisible(false);
            QImage exposed(view->viewport()->size(), QImage::Format_RGB32);
            exposed.fill(Qt::black);
            QPainter exposedPainter(&exposed);
            view->render(&exposedPainter);
            exposedPainter.end();
            imageItem->setVisible(true);
            for (const QPoint point : edgePoints)
                QVERIFY2(exposed.pixelColor(point) == exposedBackground,
                         "Exposed viewport pixels must render the sentinel background.");
            const QString captures = qEnvironmentVariable("GE_VIEWPORT_CAPTURE_DIR");
            if (!captures.isEmpty() && center == QPointF(500.15, 510.85))
            {
                QVERIFY(QDir().mkpath(captures));
                QVERIFY(view->viewport()->grab().save(captures + QLatin1Char('/')
                    + QString::fromLatin1(QTest::currentDataTag()) + QStringLiteral(".png")));
            }
        }
    }

    void nativeTileDeferredPanCoversViewport()
    {
        ImageViewBackend backend;
        backend.resize(160, 120);
        backend.show();
        backend.widget()->setFitMode(false);
        backend.setImage(publishedImage(makeSolidRgba32(1024, 1024, 30, 60, 90, kRgbx32)));
        QTRY_VERIFY(backend.nativeTileDisplayed());
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view != nullptr);
        for (const double zoom : {1.0, 1.25, 3.7, 64.0})
        {
            backend.widget()->setZoomFactor(zoom);
            QVERIFY(backend.widget()->setViewportCenter(QPointF(500.15, 510.85)));
            for (const int delta : {37, -75, 100000, -100000})
            {
                const QPointF previousCenter = backend.widget()->viewportCenter();
                const QPoint local = view->viewport()->rect().center();
                QWheelEvent wheel(local, view->viewport()->mapToGlobal(local), QPoint(0, delta),
                    QPoint(), Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
                QApplication::sendEvent(view->viewport(), &wheel);
                QTRY_VERIFY(backend.widget()->viewportCenter() != previousCenter);
                const auto exposed = [&]()
                {
                    return view->viewportTransform().inverted()
                        .mapRect(QRectF(view->viewport()->rect())).toAlignedRect()
                        .intersected(QRect(0, 0, 1024, 1024));
                };
                QTRY_VERIFY(backend.displayedNativeTileRect().contains(exposed()));
            }
        }
    }

    void nativeTileCropsHighResolutionBayerInsteadOfFullFrame()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);

        const ImageSamples source = makeBayerImage(800, 600);
        backend.setImage(publishedImage(source));

        QTRY_VERIFY(backend.nativeTileDisplayed());
        const QRect tile = backend.displayedNativeTileRect();
        QVERIFY(tile.isValid());
        QVERIFY(tile.width() < source.width);
        QVERIFY(tile.height() < source.height);
        QCOMPARE(tile.left() % 2, 0);
        QCOMPARE(tile.top() % 2, 0);
        QVERIFY(tile.intersects(backend.widget()->visibleLogicalRect()));
        QVERIFY(backend.widget()->image().width() < source.width);
        QVERIFY(backend.widget()->image().height() < source.height);
    }

    void nativeTileCropsYcbcrAndPackedRgbColorConversion()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);

        backend.setImage(publishedImage(makeNativeImage(GraphicsPixelFormat::YCbCr422_8, 800, 600)));
        QTRY_VERIFY(backend.nativeTileDisplayed());
        QRect tile = backend.displayedNativeTileRect();
        QVERIFY(tile.isValid());
        QVERIFY(tile.width() < 800);
        QVERIFY(tile.height() < 600);
        QCOMPARE(tile.left() % 2, 0);
        QCOMPARE(tile.width() % 2, 0);

        backend.setImage(publishedImage(makeNativeImage(GraphicsPixelFormat::RGB10p, 800, 600)));
        // Same-size live frames keep the previous tile visible until the new
        // crop is accepted. Both formats may align to the same source rect;
        // completion, rather than a geometry change, identifies the new tile.
        bool presented = false;
        backend.whenPresented([&presented]() { presented = true; });
        QTRY_VERIFY(presented);
        tile = backend.displayedNativeTileRect();
        QVERIFY(tile.isValid());
        QVERIFY(tile.width() < 800);
        QVERIFY(tile.height() < 600);
        QCOMPARE(tile.left() % 4, 0);
    }

    void mono8FitKeepsFullFrameWithoutSamplingIndicator()
    {
        ImageViewBackend backend;
        backend.resize(240, 180);
        backend.show();
        backend.widget()->setFitMode(true);

        backend.setImage(publishedImage(makeNativeImage(GraphicsPixelFormat::Mono8, 1280, 1024)));
        QTRY_VERIFY(backend.widget()->fitPresentationSize(QSize(1280, 1024)) != QSize(1280, 1024));
        QVERIFY(!backend.fitSamplingDisplayed());
        QCOMPARE(backend.widget()->image().size(), QSize(1280, 1024));
    }

    void directRgb24KeepsFullFramePathWithoutNativeTiles()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);

        backend.setImage(publishedImage(makeNativeImage(GraphicsPixelFormat::RGB8, 800, 600)));
        QTest::qWait(80);
        QVERIFY(!backend.nativeTileDisplayed());
        QVERIFY(backend.displayedNativeTileRect().isNull());
    }

    void nativeTileStateTracksDisplayedTile()
    {
        ImageViewBackend backend;
        backend.resize(640, 480);
        backend.show();
        backend.widget()->setFitMode(false);

        QSignalSpy stateSpy(&backend, &ImageViewBackend::nativeTileDisplayedChanged);
        backend.setImage(publishedImage(makeBayerImage(640, 480)));

        QTRY_VERIFY(backend.nativeTileDisplayed());
        QVERIFY(!stateSpy.isEmpty());
        QCOMPARE(stateSpy.last().at(0).toBool(), true);

        backend.widget()->setFitMode(true);
        QTRY_VERIFY(!backend.nativeTileDisplayed());
        QCOMPARE(stateSpy.last().at(0).toBool(), false);
    }

    void liveNativeTileKeepsPerformanceStateWhileNextFrameConverts()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(publishedImage(makeBayerImage(800, 600)));
        QTRY_VERIFY(backend.nativeTileDisplayed());

        QSignalSpy stateSpy(&backend, &ImageViewBackend::nativeTileDisplayedChanged);
        backend.setImage(publishedImage(makeBayerImage(800, 600)));

        QVERIFY(backend.nativeTileDisplayed());
        QTRY_VERIFY_WITH_TIMEOUT(backend.nativeTileDisplayed(), graphics_test::hangLimitMs);
        for (const QList<QVariant>& emission : stateSpy)
        {
            QVERIFY(emission.at(0).toBool());
        }
    }

    void continuousNativeFramesCannotStarveFirstTile()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);

        for (int frame = 0; frame < 8; ++frame)
        {
            backend.setImage(publishedImage(makeBayerImage(2000, 1500)));
        }

        QTRY_VERIFY_WITH_TIMEOUT(backend.nativeTileDisplayed(), graphics_test::hangLimitMs);
        QVERIFY(!backend.widget()->image().isNull());
    }

    void forcedNativeTileRefreshSupersedesOlderPendingWork()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(publishedImage(makeNativeImage(GraphicsPixelFormat::Mono32, 2000, 1500)));

        ImageColorView first = backend.colorView();
        first.model = ColorLayerModel::Mono;
        first.monoSourceBits = 32;
        first.monoWindowBits = 8;
        first.monoShift = 4;
        backend.setColorView(first);
        ImageColorView latest = first;
        latest.monoShift = 12;
        backend.setColorView(latest);

        QTRY_VERIFY_WITH_TIMEOUT(backend.nativeTileDisplayed(), graphics_test::hangLimitMs);
        QCOMPARE(backend.colorView().monoShift, quint8{12});
    }

    void viewerReadoutUsesSelectedImageCoverage()
    {
        using State = GraphicsRasterSampleCoverage;
        using Regions = std::vector<GraphicsRasterCoverageRegion>;
        const auto makeFrame = [](bool withReport) {
            // Complete ordinary padded original, with a separate explicit
            // source report only in the first acquisition.
            const std::uint8_t originalBytes[]{0, 42, 23, 24, 5, 0xA1,
                                               6, 7, 25, 26, 10, 0xB2};
            const std::uint8_t independentBytes[]{11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
            const std::uint8_t plainBytes[]{31, 32, 33, 34, 35, 36, 37, 38, 39, 40};
            GraphicsSampleComponentLayout layout;
            layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
            layout.extent = GraphicsSampleExtent{5U, 2U};
            layout.parts.resize(1U);
            auto& part = layout.parts.front();
            part.kind = GraphicsSampleStorageKind::Raster;
            part.extent = layout.extent;
            part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 48U};
            part.byteOrder = GraphicsSampleByteOrder::NotApplicable;

            GraphicsFrameBuilder builder;
            auto raw = builder.addSourceComponent("original", layout, {{originalBytes, sizeof(originalBytes)}});
            if (withReport)
                raw.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U, Regions{
                    {0, 0, 2, 2, State::Measured}, {2, 0, 1, 2, State::Unavailable},
                    {3, 0, 1, 1, State::Unknown}}};
            builder.addImage("alias", raw, "Reported");
            auto independent = builder.addImage("independent", GraphicsImageSource{
                independentBytes, 5, 2, GraphicsPixelFormat::Mono8, 5, sizeof(independentBytes)},
                "Independent");
            independent.descriptor().rasterCoverage = GraphicsRasterCoverageReport{};
            builder.addImage("plain", GraphicsImageSource{
                plainBytes, 5, 2, GraphicsPixelFormat::Mono8, 5, sizeof(plainBytes)}, "Plain");
            return builder.publish();
        };
        const auto first = makeFrame(true);
        const auto replacement = makeFrame(false);
        QVERIFY(first && replacement);
        const auto aliasCoverage = first.value().imageRasterCoverage("alias");
        QVERIFY(aliasCoverage && aliasCoverage->resourceId == "original");
        const auto independentCoverage = first.value().imageRasterCoverage("independent");
        QVERIFY(independentCoverage && independentCoverage->resourceId == "independent");
        QVERIFY(!first.value().imageRasterCoverage("plain"));
        QVERIFY(!replacement.value().imageRasterCoverage("alias"));

        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.resize(400, 300);
        viewer.show();
        QVERIFY(viewer.setFrame(first.value()).admitted());
        QCOMPARE(viewer.displayMode(), GraphicsDisplayMode::Image2D);
        QTRY_COMPARE(viewer.viewState().pages.size(), std::size_t(3));
        if (viewer.viewState().sourceLayout != GraphicsSourceLayout::Tabs)
            QVERIFY(viewer.setSourceLayout(GraphicsSourceLayout::Tabs));

        const auto pageFor = [&viewer](const std::string& title) -> QString {
            for (const auto& page : viewer.viewState().pages)
                if (page.title == title) return QString::fromStdString(page.id);
            return {};
        };
        const QString reportedPage = pageFor("Reported");
        const QString independentPage = pageFor("Independent");
        const QString plainPage = pageFor("Plain");
        QVERIFY(!reportedPage.isEmpty() && !independentPage.isEmpty() && !plainPage.isEmpty());
        QVERIFY(reportedPage != independentPage && reportedPage != plainPage && independentPage != plainPage);
        const auto backendFor = [&viewer](const QString& id) -> ImageViewBackend* {
            for (auto* backend : viewer.findChildren<ImageViewBackend*>())
                if (backend->property("graphicsSourceId").toString() == id) return backend;
            return nullptr;
        };

        QVERIFY(viewer.setActive2DSource(reportedPage));
        auto* reportedBackend = backendFor(reportedPage);
        QVERIFY(reportedBackend);
        QTRY_VERIFY(!reportedBackend->widget()->image().isNull());
        QCOMPARE(reportedBackend->nativeHoverText(QPoint(0, 0)), QStringLiteral("X0 Y0 | Mono 0"));
        QCOMPARE(reportedBackend->nativeHoverText(QPoint(2, 0)), QStringLiteral("X2 Y0 | Unavailable"));
        QCOMPARE(reportedBackend->nativeHoverText(QPoint(3, 0)), QStringLiteral("X3 Y0 | Unknown coverage"));
        QCOMPARE(reportedBackend->widget()->image().pixelColor(2, 0), QColor(23, 23, 23));

        // The real offscreen widget's hover provider forwards the declared
        // readout text, not a synthetic measured pixel at the same coordinate.
        auto* view = reportedBackend->widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        QSignalSpy hover(reportedBackend, &ImageViewBackend::hoverInfoChanged);
        sendMouseMove(view->viewport(), view->mapFromScene(QPointF(2.5, 0.5)));
        QTRY_VERIFY(std::any_of(hover.cbegin(), hover.cend(), [](const auto& emission) {
            return emission.at(0).toString() == QStringLiteral("X2 Y0 | Unavailable");
        }));

        QVERIFY(viewer.setActive2DSource(independentPage));
        auto* independentBackend = backendFor(independentPage);
        QVERIFY(independentBackend);
        QTRY_VERIFY(!independentBackend->widget()->image().isNull());
        QCOMPARE(independentBackend->nativeHoverText(QPoint(2, 0)), QStringLiteral("X2 Y0 | Unknown coverage"));

        QVERIFY(viewer.setActive2DSource(plainPage));
        auto* plainBackend = backendFor(plainPage);
        QVERIFY(plainBackend);
        QTRY_VERIFY(!plainBackend->widget()->image().isNull());
        QCOMPARE(plainBackend->nativeHoverText(QPoint(2, 0)), QStringLiteral("X2 Y0 | Mono 33"));

        // Reapplying the existing page uses its own pending payload's report.
        QVERIFY(viewer.setActive2DSource(reportedPage));
        QTRY_COMPARE(reportedBackend->nativeHoverText(QPoint(2, 0)), QStringLiteral("X2 Y0 | Unavailable"));
        QVERIFY(viewer.setFrame(replacement.value()).admitted());
        QTRY_COMPARE(reportedBackend->nativeHoverText(QPoint(2, 0)), QStringLiteral("X2 Y0 | Mono 23"));
        QCOMPARE(reportedBackend->nativeHoverText(QPoint(3, 0)), QStringLiteral("X3 Y0 | Mono 24"));
        QCOMPARE(reportedBackend->widget()->image().pixelColor(2, 0), QColor(23, 23, 23));
    }

    void declaredCoverageFollowsAppliedNativeImage()
    {
        using State = GraphicsRasterSampleCoverage;
        using Regions = std::vector<GraphicsRasterCoverageRegion>;
        // Complete ordinary padded source pixels, with an explicit logical
        // coverage report; the report is not derived from the numeric codes.
        const std::uint8_t aBytes[]{0, 42, 0, 0, 5, 0xA1, 6, 7, 255, 9, 10, 0xB2};
        GraphicsSampleComponentLayout layout;
        layout.format = GraphicsFormatIdentity{GraphicsFormatAuthority::Pfnc, 0x01080001U, std::nullopt, {}};
        layout.extent = GraphicsSampleExtent{5U, 2U};
        layout.parts.resize(1U);
        layout.parts[0].kind = GraphicsSampleStorageKind::Raster;
        layout.parts[0].extent = layout.extent;
        layout.parts[0].raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, 48U};
        layout.parts[0].byteOrder = GraphicsSampleByteOrder::NotApplicable;

        GraphicsFrameBuilder aBuilder;
        auto raw = aBuilder.addSourceComponent("original", layout, {{aBytes, sizeof(aBytes)}});
        raw.descriptor().rasterCoverage = GraphicsRasterCoverageReport{0U, Regions{
            {0, 0, 2, 2, State::Measured}, {2, 0, 1, 2, State::Unavailable},
            {3, 0, 1, 1, State::Unknown}}};
        aBuilder.addImage("image", raw);
        const auto a = aBuilder.publish();
        QVERIFY(a);
        const auto coverage = a.value().imageRasterCoverage("image");
        QVERIFY(coverage && coverage->resourceId == "original");

        // An independent ordinary replacement with no report.
        const std::uint8_t bBytes[]{11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
        GraphicsFrameBuilder bBuilder;
        bBuilder.addImage("image", GraphicsImageSource{bBytes, 5, 2,
            GraphicsPixelFormat::Mono8, 5, sizeof(bBytes)});
        const auto b = bBuilder.publish();
        QVERIFY(b);
        QVERIFY(!b.value().imageRasterCoverage("image"));

        ImageViewBackend backend;
        backend.setImage(GraphicsImageHandle(a.value(), *a.value().firstImage()), {}, ImageHoverSampler::captureRasterCoverage(coverage));
        QVERIFY(!backend.widget()->image().isNull());
        QVERIFY(!backend.nativeTileDisplayed());
        QCOMPARE(backend.nativeHoverText(QPoint(0, 0)), QStringLiteral("X0 Y0 | Mono 0"));
        QCOMPARE(backend.nativeHoverText(QPoint(2, 0)), QStringLiteral("X2 Y0 | Unavailable"));
        QCOMPARE(backend.nativeHoverText(QPoint(3, 0)), QStringLiteral("X3 Y0 | Unknown coverage"));
        QCOMPARE(backend.widget()->image().pixelColor(2, 0), QColor(0, 0, 0));

        backend.setImage(GraphicsImageHandle(b.value(), *b.value().firstImage()));
        QVERIFY(!backend.widget()->image().isNull());
        QCOMPARE(backend.nativeHoverText(QPoint(2, 0)), QStringLiteral("X2 Y0 | Mono 13"));
        QCOMPARE(backend.nativeHoverText(QPoint(3, 0)), QStringLiteral("X3 Y0 | Mono 14"));
        QCOMPARE(backend.widget()->image().pixelColor(2, 0), QColor(13, 13, 13));
        const auto& original = a.value().firstSourceComponent()->payload.partBytes.front();
        QCOMPARE(original.size(), sizeof(aBytes));
        QVERIFY(std::equal(original.begin(), original.end(), std::begin(aBytes)));
    }

    void declaredCoveragePaintsOnlyInteractivePresentation_data()
    {
        QTest::addColumn<int>("path");
        QTest::newRow("mono-full") << 0;
        QTest::newRow("rgb-full") << 1;
        QTest::newRow("fit") << 2;
        QTest::newRow("tile") << 3;
    }

    void declaredCoveragePaintsOnlyInteractivePresentation()
    {
        QFETCH(int, path);
        using State = GraphicsRasterSampleCoverage;
        using Regions = std::vector<GraphicsRasterCoverageRegion>;
        const int width = path == 2 ? 512 : 96;
        const int height = width / 2;
        const auto source = path == 0
            ? makeNativeImage(GraphicsPixelFormat::Mono8, width, height)
            : makeSolidRgba32(width, height, 0, 0, 0, kRgbx32);
        const auto sourceHandle = publishedImage(source);
        QVERIFY(sourceHandle);
        const GraphicsImageReader sourceReader(sourceHandle);
        const std::vector<std::uint8_t> original(source.bytes.begin(), source.bytes.end());
        const auto quarter = static_cast<std::uint64_t>(width / 4);
        const auto rows = static_cast<std::uint64_t>(height);
        const GraphicsRasterCoverageReport report{std::nullopt, Regions{
            {0, 0, quarter, rows, State::Measured},
            {quarter, 0, quarter, rows, State::Unavailable},
            {quarter * 2, 0, quarter, rows, State::Unknown}}};
        const GraphicsRasterCoverageReport complete{std::nullopt, GraphicsCompleteRasterCoverage{}};

        ImageViewBackend backend;
        backend.resize(320, 200);
        backend.show();
        backend.widget()->setFitMode(path == 1 || path == 2);
        if (path == 0 || path == 3) backend.widget()->setZoomFactor(2.0);
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        const auto apply = [&](const GraphicsRasterCoverageReport* value) {
            const auto metadata = value == nullptr ? std::nullopt
                : std::optional<GraphicsRasterCoverageView>{GraphicsRasterCoverageView{"image", value}};
            backend.setImage(sourceHandle, {}, ImageHoverSampler::captureRasterCoverage(metadata));
            if (path == 3)
            {
                QTRY_VERIFY(backend.nativeTileDisplayed() && !backend.conversionBusy());
                QTRY_VERIFY(backend.m_tileScheduler.m_displayed
                    && backend.m_tileScheduler.m_displayed->request.sourceSerial == backend.m_nativeSourceSerial);
            }
            else QTRY_VERIFY(!backend.conversionBusy() && !backend.widget()->image().isNull());
        };
        const auto render = [&]() {
            QImage result(view->viewport()->size(), QImage::Format_RGB32);
            result.fill(Qt::white);
            QPainter painter(&result);
            view->viewport()->render(&painter, QPoint(), QRegion(), QWidget::DrawWindowBackground);
            return result;
        };
        apply(nullptr);
        QCOMPARE(backend.selectNativeRenderingPath(), path <= 1 ? ImageRenderingPolicy::Path::FullFrame
            : path == 2 ? ImageRenderingPolicy::Path::FitSampling : ImageRenderingPolicy::Path::NativeTile);
        if (path == 2) QVERIFY(backend.fitSamplingDisplayed());
        if (path == 3) QVERIFY(backend.nativeTileDisplayed());
        const QImage plain = render();
        const QImage plainRaster = backend.widget()->image();
        const QImage plainSave = backend.renderedSourceImage();
        QVERIFY(!plainRaster.isNull() && !plainSave.isNull());

        std::array<QRect, 4> areas;
        for (int index = 0; index != 4; ++index)
        {
            const QRectF interior(width * (index + 0.15) / 4.0, height * 0.2,
                                  width * 0.7 / 4.0, height * 0.6);
            areas[static_cast<std::size_t>(index)] = view->mapFromScene(interior).boundingRect();
            QVERIFY(plain.rect().contains(areas[static_cast<std::size_t>(index)]));
        }

        apply(&report);
        const QImage painted = render();
        QCOMPARE(backend.widget()->image(), plainRaster);
        QCOMPARE(backend.renderedSourceImage(), plainSave);
        QVERIFY(std::equal(original.begin(), original.end(), sourceReader.data()));
        QCOMPARE(painted.copy(areas[0]), plain.copy(areas[0]));

        const auto unavailable = painted.copy(areas[1]);
        const auto unknown = painted.copy(areas[2]);
        const auto unreported = painted.copy(areas[3]);
        QVERIFY(unavailable != plain.copy(areas[1]));
        QVERIFY(unknown != plain.copy(areas[2]));
        QVERIFY(unreported != plain.copy(areas[3]));
        const auto hasWarmPattern = [](const QImage& image) {
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                {
                    const QColor c = image.pixelColor(x, y);
                    if (c.red() > c.green() && c.green() > c.blue()) return true;
                }
            return false;
        };
        QVERIFY(hasWarmPattern(unavailable));
        QVERIFY(!hasWarmPattern(unknown) && !hasWarmPattern(unreported));

        apply(&complete);
        QCOMPARE(render(), plain);
        apply(nullptr);
        QCOMPARE(render(), plain);
        QCOMPARE(backend.widget()->image(), plainRaster);
        QCOMPARE(backend.renderedSourceImage(), plainSave);
        QVERIFY(std::equal(original.begin(), original.end(), sourceReader.data()));
    }

    void declaredCoveragePaintsEachInstalledRasterOwnRegion()
    {
        using State = GraphicsRasterSampleCoverage;
        using Regions = std::vector<GraphicsRasterCoverageRegion>;
        const QSize sourceSize(400, 200);
        QImage full(sourceSize, QImage::Format_RGB32);
        full.fill(Qt::black);
        const auto unavailable = std::make_shared<const GraphicsRasterCoverageReport>(
            GraphicsRasterCoverageReport{std::nullopt, Regions{{0, 0, 400, 200, State::Unavailable}}});
        const auto unknown = std::make_shared<const GraphicsRasterCoverageReport>(
            GraphicsRasterCoverageReport{std::nullopt, Regions{}});
        const auto complete = std::make_shared<const GraphicsRasterCoverageReport>(
            GraphicsRasterCoverageReport{std::nullopt, GraphicsCompleteRasterCoverage{}});

        ImageViewWidget widget;
        widget.resize(160, 100);
        widget.show();
        widget.setFitMode(false);
        widget.setZoomFactor(1.0);
        widget.setImageWithRasterCoverage(full, sourceSize, 0, unavailable);
        QVERIFY(widget.setViewportCenter(QPointF(200, 100)));
        widget.beginTiledContent(sourceSize);
        const QRect rect = widget.visibleLogicalRect();
        QVERIFY(rect.isValid() && rect.left() > 20 && rect.width() < sourceSize.width());
        QImage tile(rect.size(), QImage::Format_RGB32);
        tile.fill(Qt::black);
        QVERIFY(widget.setTileImageWithRasterCoverage(tile, rect, 0, unknown));
        QCOMPARE(widget.image(), tile);

        // Render ordinary installed scene content, including the existing
        // non-overlapped previous full raster, without moving the viewport
        // or relying on a pending conversion or timing-sensitive state.
        auto* view = widget.findChild<QGraphicsView*>();
        QVERIFY(view && view->scene());
        const auto render = [&]() {
            QImage result(sourceSize, QImage::Format_RGB32);
            result.fill(Qt::white);
            QPainter painter(&result);
            view->scene()->render(&painter, QRectF(QPointF(), sourceSize), QRectF(QPointF(), sourceSize));
            return result;
        };
        const QRect previousArea(5, 20, rect.left() - 10, 40);
        const QRect currentArea = rect.adjusted(4, 4, -4, -4);
        QVERIFY(currentArea.isValid());
        const auto warm = [](const QImage& image) {
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                {
                    const QColor c = image.pixelColor(x, y);
                    if (c.red() > c.green() && c.green() > c.blue()) return true;
                }
            return false;
        };
        const QImage first = render();
        QVERIFY(warm(first.copy(previousArea)));
        QVERIFY(!warm(first.copy(currentArea)));
        QVERIFY(first.copy(currentArea) != full.copy(currentArea));

        // A normal replacement of the same current tile must not replace the
        // still-displayed previous region's distinct report.
        QVERIFY(widget.setTileImageWithRasterCoverage(tile, rect, 0, complete));
        const QImage second = render();
        QCOMPARE(second.copy(previousArea), first.copy(previousArea));
        QCOMPARE(second.copy(currentArea), full.copy(currentArea));

        widget.setImage(full);
        const QImage plain = render();
        QCOMPARE(plain.copy(previousArea), full.copy(previousArea));
        QCOMPARE(plain.copy(currentArea), full.copy(currentArea));
        QCOMPARE(widget.image(), full);
    }

    void declaredCoverageReachesZoomedBackendTileLabels()
    {
        using State = GraphicsRasterSampleCoverage;
        using Regions = std::vector<GraphicsRasterCoverageRegion>;
        const auto a = makeSolidRgba32(64, 64, 8, 90, 170, kRgbx32);
        const auto b = makeSolidRgba32(64, 64, 30, 60, 90, kRgbx32);
        const auto aHandle = publishedImage(a);
        const auto bHandle = publishedImage(b);
        QVERIFY(aHandle && bHandle);
        const GraphicsRasterCoverageReport report{std::nullopt, Regions{
            {0, 0, 31, 64, State::Measured}, {31, 0, 1, 64, State::Unavailable},
            {32, 0, 32, 64, State::Unknown}}};
        const auto coverage = std::optional<GraphicsRasterCoverageView>{GraphicsRasterCoverageView{"image", &report}};

        ImageViewBackend backend;
        backend.resize(480, 320);
        backend.show();
        backend.widget()->setFitMode(false);
        backend.setImage(aHandle, {}, ImageHoverSampler::captureRasterCoverage(coverage));
        QTRY_VERIFY(backend.nativeTileDisplayed() && !backend.conversionBusy());
        const auto revisionCoverage = backend.m_nativeRasterCoverage;
        QVERIFY(revisionCoverage);
        backend.widget()->setZoomFactor(96.0);
        QVERIFY(backend.widget()->setViewportCenter(QPointF(31.5, 31.5)));
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        const auto rendered = [&]() {
            QImage result(view->viewport()->size(), QImage::Format_RGB32);
            result.fill(Qt::white);
            QPainter painter(&result);
            view->viewport()->render(&painter, QPoint(), QRegion(), QWidget::DrawWindowBackground);
            return result;
        };
        const auto currentLabels = [&]() {
            const auto& displayed = backend.m_tileScheduler.m_displayed;
            return displayed && displayed->request.sourceSerial == backend.m_nativeSourceSerial
                && displayed->request.capturePixelValues && !backend.conversionBusy();
        };
        QTRY_VERIFY(currentLabels());
        QCOMPARE(backend.m_nativeRasterCoverage.get(), revisionCoverage.get());
        const auto visible = backend.widget()->visibleLogicalRect();
        QVERIFY(visible.contains(QPoint(31, 31)) && visible.contains(QPoint(32, 31)));
        const auto rect = backend.displayedNativeTileRect();
        QVERIFY(rect.contains(QPoint(31, 31)) && rect.contains(QPoint(32, 31)));
        const QImage actualA = rendered();
        // Compare the actual backend-installed provider's rendered labels
        // with an independent expected provider, using the same viewport.
        const auto expectedProvider = [rect](const QPoint& p) {
            if (!rect.contains(p)) return QString();
            if (p.x() == 31) return QStringLiteral("Unavailable");
            if (p.x() >= 32) return QStringLiteral("Unknown");
            return QStringLiteral("R 8\nG 90\nB 170");
        };
        backend.widget()->setPixelValueProvider(expectedProvider);
        const QImage expectedA = rendered();
        QCOMPARE(actualA, expectedA);
        backend.widget()->setPixelValueProvider([rect, expectedProvider](const QPoint& p) {
            if (rect.contains(p) && p.x() == 31) return QStringLiteral("R 8\nG 90\nB 170");
            return expectedProvider(p);
        });
        QVERIFY(expectedA != rendered());
        backend.widget()->setPixelValueProvider([rect, expectedProvider](const QPoint& p) {
            if (rect.contains(p) && p.x() >= 32) return QStringLiteral("R 8\nG 90\nB 170");
            return expectedProvider(p);
        });
        QVERIFY(expectedA != rendered());

        // New complete source, no report; actual accepted tile labels return
        // to the ordinary measured values and do not inherit the metadata.
        backend.setImage(bHandle);
        QTRY_VERIFY(currentLabels());
        QVERIFY(!backend.m_nativeRasterCoverage);
        const auto rectB = backend.displayedNativeTileRect();
        const QImage actualB = rendered();
        backend.widget()->setPixelValueProvider([rectB](const QPoint& p) {
            return rectB.contains(p) ? QStringLiteral("R 30\nG 60\nB 90") : QString();
        });
        QCOMPARE(actualB, rendered());
    }

    void declaredCoverageFollowsCapturedTileLabels()
    {
        using State = GraphicsRasterSampleCoverage;
        using Regions = std::vector<GraphicsRasterCoverageRegion>;
        // A complete ordinary RGBX raster: measured colors are unchanged;
        // coverage is supplied independently of the stored channel values.
        const auto a = makeSolidRgba32(8, 4, 8, 90, 170, kRgbx32);
        const auto b = makeSolidRgba32(8, 4, 30, 60, 90, kRgbx32);
        const auto aHandle = publishedImage(a);
        const auto bHandle = publishedImage(b);
        QVERIFY(aHandle && bHandle);

        const auto report = GraphicsRasterCoverageReport{std::nullopt, Regions{
            {0, 0, 2, 4, State::Measured},
            {2, 0, 1, 4, State::Unavailable},
            {3, 0, 1, 4, State::Unknown}}};
        const auto coverage = std::optional<GraphicsRasterCoverageView>{GraphicsRasterCoverageView{"image", &report}};

        QObject context;
        NativeTileScheduler::PixelValues labels;
        QImage raster;
        NativeTileScheduler scheduler(&context,
            [&](const QImage& image, const QRect&, NativeTileScheduler::PixelValues values) {
                raster = image;
                labels = std::move(values);
                return true;
            }, []() {}, []() {});
        NativeTileScheduler::Request request;
        request.source = aHandle;
        request.original = aHandle;
        request.plan = ImageDisplayPlan::resolve(aHandle, {});
        request.colorView = request.plan.view;
        request.sourceRect = QRect(0, 0, a.width, a.height);
        request.presentationSize = request.sourceRect.size();
        request.capturePixelValues = true;
        request.sourceSerial = 1U;
        request.rasterCoverage = ImageHoverSampler::captureRasterCoverage(coverage);
        QVERIFY(scheduler.request(request, request.sourceRect, false));
        QTRY_VERIFY(bool(labels) && !scheduler.busy());
        QCOMPARE(labels(QPoint(0, 0)), QStringLiteral("R 8\nG 90\nB 170"));
        QCOMPARE(labels(QPoint(2, 0)), QStringLiteral("Unavailable"));
        QCOMPARE(labels(QPoint(3, 0)), QStringLiteral("Unknown"));
        QCOMPARE(raster.pixelColor(2, 0), QColor(8, 90, 170));
        const auto acceptedLabels = labels;

        request.source = bHandle;
        request.original = bHandle;
        request.plan = ImageDisplayPlan::resolve(bHandle, {});
        request.colorView = request.plan.view;
        request.rasterCoverage.reset();
        ++request.sourceSerial;
        QVERIFY(scheduler.request(request, request.sourceRect, false));
        QTRY_VERIFY(!scheduler.busy());
        QCOMPARE(labels(QPoint(2, 0)), QStringLiteral("R 30\nG 60\nB 90"));
        QCOMPARE(labels(QPoint(3, 0)), QStringLiteral("R 30\nG 60\nB 90"));
        QCOMPARE(acceptedLabels(QPoint(2, 0)), QStringLiteral("Unavailable"));
        QCOMPARE(acceptedLabels(QPoint(3, 0)), QStringLiteral("Unknown"));
        QCOMPARE(raster.pixelColor(2, 0), QColor(30, 60, 90));
    }

    void nativeTileHoverWaitsForAcceptedSource_data()
    {
        QTest::addColumn<bool>("packedRgb10");
        QTest::newRow("typed-rgbx8") << false;
        QTest::newRow("packed-rgb10") << true;
    }

    void nativeTileHoverWaitsForAcceptedSource()
    {
        QFETCH(bool, packedRgb10);
        const auto make = [&](const bool next) -> ImageSamples {
            if (!packedRgb10)
                return next ? makeSolidRgba32(64, 64, 230, 11, 14, kRgbx32)
                            : makeSolidRgba32(64, 64, 8, 90, 170, kRgbx32);
            ImageSamples image = makeNativeImage(GraphicsPixelFormat::RGB10p, 3, 2);
            const unsigned values[3] = {next ? 33U : 32U, next ? 361U : 360U, next ? 681U : 680U};
            auto* const row = image.bytes.data() + image.stride;
            for (int component = 0; component < 3; ++component)
                for (int bit = 0; bit < 10; ++bit)
                {
                    const int offset = (2 * 3 + component) * 10 + bit;
                    if (((values[component] >> bit) & 1U) != 0U)
                        row[offset / 8] |= static_cast<std::uint8_t>(1U << (offset % 8));
                }
            return image;
        };
        const auto a = make(false), b = make(true);
        const auto aHandle = publishedImage(a);
        const auto bHandle = publishedImage(b);
        QVERIFY(aHandle && bHandle);
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(aHandle);
        QTRY_VERIFY(backend.nativeTileDisplayed() && !backend.conversionBusy());
        auto& scheduler = backend.m_tileScheduler;
        const auto displayedA = scheduler.displayedSourceSerial();
        QVERIFY(displayedA && *displayedA == backend.m_nativeSourceSerial);
        const QPoint pixel(2, 1);
        QVERIFY(scheduler.displayedRect().contains(pixel));
        const auto oldRaster = backend.widget()->image();
        QVERIFY(!oldRaster.isNull());

        // Original numeric codes, not the RGB shown by the reduced display raster.
        const QString expectedA = packedRgb10 ? QStringLiteral("X2 Y1 | RGB 32 360 680")
                                              : QStringLiteral("X2 Y1 | RGB 8 90 170");
        const QString expectedB = packedRgb10 ? QStringLiteral("X2 Y1 | RGB 33 361 681")
                                              : QStringLiteral("X2 Y1 | RGB 230 11 14");
        QCOMPARE(backend.nativeHoverText(pixel), expectedA);
        QSemaphore entered, release;
        scheduler.m_pool.start([&] { entered.release(); release.acquire(); });
        const auto unblock = qScopeGuard([&] { release.release(); scheduler.m_pool.waitForDone(); });
        QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
        backend.setImage(bHandle);
        QVERIFY(scheduler.busy());
        QVERIFY(backend.m_nativeSourceSerial != *displayedA);
        QCOMPARE(scheduler.displayedSourceSerial(), displayedA);
        QCOMPARE(backend.widget()->image(), oldRaster);
        const auto hoverWhileAIsDisplayed = backend.nativeHoverText(pixel);

        release.release();
        QTRY_VERIFY(!backend.conversionBusy());
        QCOMPARE(scheduler.displayedSourceSerial(), std::optional<std::uint64_t>(backend.m_nativeSourceSerial));
        QCOMPARE(backend.nativeHoverText(pixel), expectedB);
        QCOMPARE(backend.widget()->image() == oldRaster, packedRgb10);
        QCOMPARE(hoverWhileAIsDisplayed, QStringLiteral("X2 Y1 | Unavailable"));
    }

    void nativeTileHoverRepublishesStationaryPointerAfterAccept()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        const auto a = makeSolidRgba32(800, 600, 8, 90, 170, kRgbx32);
        const auto b = makeSolidRgba32(800, 600, 230, 11, 14, kRgbx32);
        const auto c = makeSolidRgba32(800, 600, 17, 180, 25, kRgbx32);
        backend.setImage(publishedImage(a));
        QTRY_VERIFY(backend.nativeTileDisplayed() && !backend.conversionBusy());
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        QSignalSpy hover(&backend, &ImageViewBackend::hoverInfoChanged);
        const auto hasSuffix = [&](const QString& suffix) {
            return std::any_of(hover.cbegin(), hover.cend(), [&](const auto& emission) {
                return emission.at(0).toString().endsWith(suffix);
            });
        };
        const auto center = backend.widget()->visibleLogicalRect().center();
        sendMouseMove(view->viewport(), view->mapFromScene(QPointF(center) + QPointF(0.5, 0.5)));
        QTRY_VERIFY(hasSuffix(QStringLiteral(" | RGB 8 90 170")));

        QSemaphore entered, release;
        auto& scheduler = backend.m_tileScheduler;
        scheduler.m_pool.start([&] { entered.release(); release.acquire(); });
        const auto unblock = qScopeGuard([&] { release.release(); scheduler.m_pool.waitForDone(); });
        QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
        hover.clear();
        backend.setImage(publishedImage(b));
        QVERIFY(backend.conversionBusy());
        // No further pointer event: the existing stationary hover cadence must
        // publish the unavailable state while A remains the shown raster.
        QTRY_VERIFY(hasSuffix(QStringLiteral(" | Unavailable")));
        QVERIFY(!hasSuffix(QStringLiteral(" | RGB 230 11 14")));
        // Replace B before it can be accepted. No intermediate B readout may
        // be published over A or C, and C must not require a new mouse move.
        backend.setImage(publishedImage(c));
        QVERIFY(backend.conversionBusy());
        release.release();
        QTRY_VERIFY(!backend.conversionBusy());
        QTRY_VERIFY(hasSuffix(QStringLiteral(" | RGB 17 180 25")));
        QVERIFY(!hasSuffix(QStringLiteral(" | RGB 230 11 14")));
    }

    void affineRangeViewUsesPhysicalAspectAndOriginalHover_data()
    {
        QTest::addColumn<bool>("unitless");
        QTest::newRow("right-angle-unitless") << true;
        QTest::newRow("three-four-five-micrometres") << false;
    }

    void affineRangeViewUsesPhysicalAspectAndOriginalHover()
    {
        QFETCH(bool, unitless);
        RangeSamples range;
        range.width = 3; range.height = 2;
        range.lengthUnit = unitless ? GraphicsLengthUnit::Unspecified : GraphicsLengthUnit::Micrometer;
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::AffinePhysical;
        if (unitless)
        {
            range.xOffset = 17.0; range.yOffset = -6.25;
            range.xScale = 0.; range.yScale = 0.;
            range.xRowStep = -1.5; range.yColumnStep = 0.25;
        }
        else
        {
            range.xOffset = 1250.0; range.yOffset = -750.0;
            range.xScale = 150.0; range.yScale = 900.0;
            range.xRowStep = -1200.0; range.yColumnStep = 200.0;
        }
        range.zValues = makeSpan<float>({10,11,12,13,14,15});
        range.intensityValues = makeSpan<float>({20,22,24,26,28,30});
        range.validMask = makeSpan<std::uint8_t>({1,1,1,1,0,1});
        range.intensityValidMask = makeSpan<std::uint8_t>({1,1,1,0,1,1});
        QVERIFY(publishedRange(range).isValid());
        const GraphicsRangeReader reader(publishedRange(range));
        QVERIFY(!reader.value(RangeFrameChannel::Range, 1, 1, range.lengthUnit));
        QCOMPARE(reader.value(RangeFrameChannel::Intensity, 1, 1, range.lengthUnit), std::optional<double>(28.0));

        ImageViewBackend backend;
        backend.resize(640, 480);
        backend.show();
        backend.widget()->setFitMode(false);
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        QSignalSpy hover(&backend, &ImageViewBackend::hoverInfoChanged);

        const auto verifyAccepted = [&](const RangeSamples& source, double aspect, const QString& expected) {
            backend.setRangeFrame(publishedRange(source), RangeFrameChannel::Intensity);
            backend.widget()->setZoomFactor(24.0);
            // The actual displayed tile must have the new source before
            // inspecting its mapping or numeric readout.
            QTRY_VERIFY(backend.nativeTileDisplayed() && !backend.conversionBusy());
            QTRY_VERIFY(backend.displayedNativeTileRect().contains(QPoint(1, 1)));
            QTRY_COMPARE(backend.rangeHoverText(QPoint(1, 1)), expected);
            const auto state = backend.widget()->viewportState();
            const auto& toViewport = state.sourceToViewport;
            QVERIFY(toViewport[0] > 0.0);
            QVERIFY(std::abs(toViewport[4] / toViewport[0] - aspect) < 1.e-9);
            QVERIFY(std::abs(toViewport[1]) < 1.e-9 && std::abs(toViewport[3]) < 1.e-9);

            // Move at the actual visible centre of the original grid sample,
            // using Qt's production source-to-viewport mapping, not raster
            // coordinates from a preview. Assert the resulting user readout.
            const auto mouse = view->mapFromScene(QPointF(1.5, 1.5));
            QVERIFY(view->viewport()->rect().contains(mouse));
            hover.clear();
            const auto hasExpected = [&] {
                sendMouseMove(view->viewport(), mouse);
                return std::any_of(hover.cbegin(), hover.cend(), [&](const auto& emission) {
                    return emission.at(0).toString() == expected;
                });
            };
            QTRY_VERIFY(hasExpected());
        };

        // Both differ from 1:1 and from the ratio of diagonal coefficients.
        // Pixel order remains the source grid; coordinates are the actual
        // world pair, and the missing Z does not erase valid Intensity.
        verifyAccepted(range, 6.0, unitless ? QStringLiteral("X15.5 Y-6 | Intensity 28")
            : QString::fromUtf8("X200 µm Y350 µm | Intensity 28"));
        // A subsequent, already-supported uniform source must install its
        // own aspect and coordinates rather than retain the affine basis.
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        range.xOffset = range.yOffset = 0.0;
        range.xScale = 1.0; range.yScale = 2.0;
        range.xRowStep = range.yColumnStep = 0.0;
        verifyAccepted(range, 2.0, unitless ? QStringLiteral("X1 Y2 | Intensity 28")
            : QString::fromUtf8("X1 µm Y2 µm | Intensity 28"));
        // A reversed spacing keeps its magnitude for the aspect ratio.
        range.xScale = -1.0; range.yScale = 2.0;
        verifyAccepted(range, 2.0, unitless ? QStringLiteral("X-1 Y2 | Intensity 28")
            : QString::fromUtf8("X-1 µm Y2 µm | Intensity 28"));
        range.xScale = 1.0; range.yScale = -2.0;
        verifyAccepted(range, 2.0, unitless ? QStringLiteral("X1 Y-2 | Intensity 28")
            : QString::fromUtf8("X1 µm Y-2 µm | Intensity 28"));
    }

    void rangeTileHoverWaitsForAcceptedChannel()
    {
        RangeSamples range;
        range.width = range.height = 4;
        range.zValues = makeSpan<float>(std::vector<float>(16, 2.f));
        range.confidenceValues = makeSpan<float>(std::vector<float>(16, 0.5f));
        range.xyCoordinateMode = RangeFrameXYCoordinateMode::PixelGrid;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        QVERIFY(publishedRange(range).isValid());
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setRangeFrame(publishedRange(range), RangeFrameChannel::Range);
        QTRY_VERIFY(backend.nativeTileDisplayed() && !backend.conversionBusy());
        const QPoint pixel(2, 1);
        QCOMPARE(backend.rangeHoverText(pixel), QStringLiteral("X2 Y1 | Range 2 mm"));
        const auto oldRaster = backend.widget()->image();

        QSemaphore entered, release;
        auto& scheduler = backend.m_tileScheduler;
        scheduler.m_pool.start([&] { entered.release(); release.acquire(); });
        const auto unblock = qScopeGuard([&] { release.release(); scheduler.m_pool.waitForDone(); });
        QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
        backend.setRangeFrame(publishedRange(range), RangeFrameChannel::Confidence);
        QVERIFY(backend.conversionBusy());
        QCOMPARE(backend.widget()->image(), oldRaster);
        const auto hoverWhileRangeIsDisplayed = backend.rangeHoverText(pixel);
        release.release();
        QTRY_VERIFY(!backend.conversionBusy());
        QCOMPARE(backend.rangeHoverText(pixel), QStringLiteral("X2 Y1 | Confidence 0.5"));
        QCOMPARE(hoverWhileRangeIsDisplayed, QStringLiteral("X2 Y1 | Unavailable"));
    }

    void nativeHoverDistinguishesCurrentTileFromPreviousCoverage()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(publishedImage(makeSolidRgba32(800, 600, 8, 90, 170, kRgbx32)));
        QTRY_VERIFY(backend.nativeTileDisplayed() && !backend.conversionBusy());
        QVERIFY(backend.widget()->setViewportCenter(QPointF(300, 250)));
        QTRY_VERIFY(!backend.conversionBusy());
        const auto oldRect = backend.displayedNativeTileRect();
        QVERIFY(oldRect.contains(QPoint(300, 250)));

        QSemaphore entered, release;
        auto& scheduler = backend.m_tileScheduler;
        scheduler.m_pool.start([&] { entered.release(); release.acquire(); });
        const auto unblock = qScopeGuard([&] { release.release(); scheduler.m_pool.waitForDone(); });
        QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVERIFY(backend.widget()->setViewportCenter(QPointF(360, 250)));
        backend.setImage(publishedImage(makeSolidRgba32(800, 600, 230, 11, 14, kRgbx32)));
        release.release();
        QTRY_VERIFY(!backend.conversionBusy());
        const auto currentRect = backend.displayedNativeTileRect();
        const auto overlap = currentRect.intersected(oldRect);
        const QPoint previousOnly(oldRect.left(), overlap.center().y());
        QVERIFY(overlap.isValid() && currentRect.contains(QPoint(360, 250)));
        QVERIFY(oldRect.contains(previousOnly) && !currentRect.contains(previousOnly));
        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view);
        const auto rasterAt = [&](const QPoint pixel) {
            QImage raster(1, 1, QImage::Format_RGB32);
            raster.fill(Qt::black);
            QPainter painter(&raster);
            view->scene()->render(&painter, QRectF(0, 0, 1, 1), QRectF(pixel, QSize(1, 1)));
            painter.end();
            return raster.pixelColor(0, 0);
        };
        // The current tile wins in the overlap; the older raster is still
        // painted outside it. The latest source cannot describe that underlay.
        QCOMPARE(rasterAt(overlap.center()), QColor(230, 11, 14));
        QCOMPARE(rasterAt(previousOnly), QColor(8, 90, 170));
        QVERIFY(backend.nativeHoverText(overlap.center()).endsWith(QStringLiteral(" | RGB 230 11 14")));
        QVERIFY(backend.nativeHoverText(previousOnly).endsWith(QStringLiteral(" | Unavailable")));
        QVERIFY(backend.nativeHoverText(QPoint(0, 0)).endsWith(QStringLiteral(" | Unavailable")));
    }

    void nativeTileHoverReadsOnlyThePointedPixel()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(publishedImage(makeBayerImage(800, 600)));
        QTRY_VERIFY(backend.nativeTileDisplayed());

        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view != nullptr);
        QSignalSpy hoverSpy(&backend, &ImageViewBackend::hoverInfoChanged);
        const QPoint pixel = backend.widget()->visibleLogicalRect().center();
        const QPoint viewportPoint = view->mapFromScene(QPointF(pixel) + QPointF(0.5, 0.5));
        sendMouseMove(view->viewport(), viewportPoint);
        QTRY_VERIFY(!hoverSpy.isEmpty());
        const QString text = hoverSpy.last().at(0).toString();
        QVERIFY2(text.contains(QStringLiteral(" | RGB ")), qPrintable(text));
        QVERIFY(!text.contains(QStringLiteral("Bayer")));
        // D5: the raw CFA code and its color come first.
        const QRegularExpressionMatch position =
            QRegularExpression(QStringLiteral("^X(\\d+) Y(\\d+) ")).match(text);
        QVERIFY2(position.hasMatch(), qPrintable(text));
        const int hoverX = position.captured(1).toInt();
        const int hoverY = position.captured(2).toInt();
        const QString channel = (hoverX & 1) == 0 && (hoverY & 1) == 0 ? QStringLiteral("R")
            : ((hoverX & 1) != 0 && (hoverY & 1) != 0 ? QStringLiteral("B") : QStringLiteral("G"));
        QVERIFY2(text.contains(QStringLiteral(" | Raw %1 0 | RGB ").arg(channel)), qPrintable(text));
    }

    void nativeIntegerConversionPreservesSeparateDisplayAndCodePrecision()
    {
        using Format = GraphicsPixelFormat;
        using Alignment = ImageSampleOrder;
        struct Fixture { Format format; int bits, count; bool bgr, alpha; };
        const Fixture cases[]{
            {Format::Mono10, 10, 1, false, false},
            {Format::Mono12, 12, 1, false, false},
            {Format::Mono14, 14, 1, false, false},
            {Format::BGRa12, 12, 4, true, true},
            {kRgbx10, 10, 4, false, false},
            {Format::BGR16, 16, 3, true, false},
        };
        constexpr int width = 5, height = 3;
        for (const auto& entry : cases)
            for (const auto alignment : {Alignment::Packed, Alignment::LowBits, Alignment::HighBits})
                {
                    if (alignment != Alignment::Packed && !(entry.bits > 8 && entry.bits < 16))
                        continue;
                    const PixelLayout layout = pixelLayout(entry.format, alignment);
                    const bool word = alignment != Alignment::Packed;
                    const unsigned mask = (1U << entry.bits) - 1U;
                    const auto code = [&](int x, int y, int c) {
                        return (0xce7U + 619U * x + 131U * y + 97U * c) & mask;
                    };
                    const int storageBits = word ? 16 : entry.bits;
                    const int rowBytes = (width * entry.count * storageBits + 7) / 8;
                    const int stride = rowBytes + 3;
                    QCOMPARE(rowBytesFor(layout, width), rowBytes);
                    const auto source = buildNativeImage(entry.format, width, height, stride,
                        [&](std::uint8_t* bytes) {
                            for (int y = 0; y < height; ++y)
                            {
                                auto* row = bytes + y * stride;
                                for (int x = 0; x < width; ++x)
                                    for (int c = 0; c < entry.count; ++c)
                                    {
                                        auto value = code(x, y, c);
                                        if (word)
                                            value = alignment == Alignment::HighBits
                                                ? (value << (16 - entry.bits)) | ((1U << (16 - entry.bits)) - 1U)
                                                : value | (0xFFFFU ^ mask);
                                        for (int bit = 0; bit < storageBits; ++bit)
                                        {
                                            const int offset = (x * entry.count + c) * storageBits + bit;
                                            if ((value & (1U << bit)) != 0U)
                                                row[offset / 8] |= static_cast<std::uint8_t>(1U << (offset % 8));
                                        }
                                    }
                                std::fill(row + rowBytes, row + stride, std::uint8_t{0xe1});
                            }
                        }, alignment);
                    const auto handle = publishedImage(source);
                    QVERIFY(handle);
                    const GraphicsImageReader reader(handle);
                    QVERIFY(reader.isValid());

                    QImage buffer;
                    for (const auto size : {QSize(width, height), QSize(3, 2)})
                    {
                        const auto output = NativeImageConversion::convertGraphicsImageToQImage(reader, buffer, size, 1);
                        QCOMPARE(output.size(), size);
                        for (int y = 0; y < size.height(); ++y)
                            for (int x = 0; x < size.width(); ++x)
                            {
                                const int sx = x * width / size.width(), sy = y * height / size.height();
                                if (entry.count == 1)
                                {
                                    QCOMPARE(output.format(), QImage::Format_Grayscale16);
                                    quint16 observed = 0;
                                    std::memcpy(&observed, output.constScanLine(y) + 2 * x, sizeof(observed));
                                    QCOMPARE(observed, static_cast<quint16>(code(sx, sy, 0)));
                                }
                                else
                                {
                                    const auto byte = [&](int c) { return static_cast<int>(code(sx, sy, c) >> (entry.bits - 8)); };
                                    QCOMPARE(output.pixelColor(x, y),
                                        QColor(byte(entry.bgr ? 2 : 0), byte(1), byte(entry.bgr ? 0 : 2),
                                               entry.alpha ? byte(3) : 255));
                                }
                            }
                    }
                }
    }

    void packedRgbTileMatchesOriginalRowsAndCopiedReference_data()
    {
        QTest::addColumn<int>("format");
        QTest::addColumn<int>("packing");
        QTest::newRow("RGB10-packed") << int(GraphicsPixelFormat::RGB10) << int(ImageSampleOrder::Packed);
        QTest::newRow("BGR12-packed") << int(GraphicsPixelFormat::BGR12) << int(ImageSampleOrder::Packed);
        QTest::newRow("BGRA12-packed") << int(GraphicsPixelFormat::BGRa12) << int(ImageSampleOrder::Packed);
        QTest::newRow("RGBX10-low-words") << int(kRgbx10) << int(ImageSampleOrder::LowBits);
        QTest::newRow("RGB14-high-words") << int(GraphicsPixelFormat::RGB14) << int(ImageSampleOrder::HighBits);
    }

    void packedRgbTileMatchesOriginalRowsAndCopiedReference()
    {
        QFETCH(int, format);
        QFETCH(int, packing);
        const auto pixelFormat = static_cast<GraphicsPixelFormat>(format);
        const auto alignment = static_cast<ImageSampleOrder>(packing);
        const PixelLayout layout = pixelLayout(pixelFormat, alignment);
        const int componentBits = layout.bits;
        const int componentCount = layout.count;
        const bool bgr = pixelFormat == GraphicsPixelFormat::BGR12 || pixelFormat == GraphicsPixelFormat::BGRa12;
        const bool alpha = pixelFormat == GraphicsPixelFormat::BGRa12;
        constexpr int width = 9, height = 4;
        const unsigned codeMask = (1U << componentBits) - 1U;
        const bool word = alignment != ImageSampleOrder::Packed;
        const int storageBits = word ? 16 : componentBits;
        const int rowBytes = (width * componentCount * storageBits + 7) / 8;
        QCOMPARE(rowBytesFor(layout, width), rowBytes);
        const int stride = rowBytes + 3;
        const auto code = [&](int x, int y, int c) {
            return (619U * x + 131U * y + 97U * c + 0x47U) & codeMask;
        };

        const auto source = buildNativeImage(pixelFormat, width, height, stride,
            [&](std::uint8_t* bytes) {
                for (int y = 0; y < height; ++y) {
                    auto* row = bytes + y * stride;
                    for (int x = 0; x < width; ++x)
                        for (int c = 0; c < componentCount; ++c) {
                            auto value = code(x, y, c);
                            if (word)
                                value = alignment == ImageSampleOrder::HighBits
                                    ? (value << (16 - componentBits)) | ((1U << (16 - componentBits)) - 1U)
                                    : value | (0xFFFFU ^ codeMask);
                            for (int bit = 0; bit < storageBits; ++bit) {
                                const int offset = (x * componentCount + c) * storageBits + bit;
                                if (value & (1U << bit))
                                    row[offset / 8] |= static_cast<std::uint8_t>(1U << (offset % 8));
                            }
                        }
                    std::fill(row + rowBytes, row + stride, std::uint8_t{0xE1});
                }
            }, alignment);
        const auto handle = publishedImage(source);
        QVERIFY(handle);
        const GraphicsImageReader reader(handle);
        QVERIFY(reader.isValid());
        QCOMPARE(reader.stride, stride);
        const std::vector<std::uint8_t> original(source.bytes.begin(), source.bytes.end());
        const QRect requested(7, 2, 2, 2); // Nonzero tile origin, including the right/bottom edge.
        for (const auto mask : {quint8{0x07U}, quint8{0x05U}}) {
            ImageColorView view;
            view.model = ColorLayerModel::RGB;
            view.mask = mask;
            const auto plan = ImageDisplayPlan::resolve(reader, view);
            QCOMPARE(plan.decoder, ImageDisplayPlan::Decoder::PackedRgb);
            const QRect rect = NativeImageConversion::normalizedNativeTileRect(reader, plan, requested);
            QVERIFY(rect.isValid() && rect.contains(requested));
            QVERIFY(rect.x() > 0 && rect.y() > 0);
            QCOMPARE(rect.right(), width - 1);
            QCOMPARE(rect.bottom(), height - 1);

            // The tile reads the original rows in place; no projected copy exists.
            const auto cropped = NativeImageConversion::croppedNativeSource(reader, plan, requested);
            QVERIFY(cropped && cropped->isValid());
            QCOMPARE(cropped->width, rect.width());
            QCOMPARE(cropped->height, rect.height());
            QCOMPARE(cropped->handle, handle);
            QVERIFY(cropped->data() >= reader.data() && cropped->data() < reader.data() + reader.size());
            for (const auto outputSize : {rect.size(), QSize(2, 1)}) {
                const auto decodePlan = ImageDisplayPlan::forNativeDecode(plan, *cropped, outputSize, plan.rgbMask);
                QImage buffer;
                const auto expected = NativeImageConversion::convertGraphicsImageToQImage(
                    *cropped, decodePlan, buffer, outputSize, 1, view);
                const auto actual = NativeImageConversion::convertNativeTile(
                    reader, plan, requested, outputSize, view, 1);
                QCOMPARE(actual.size(), outputSize);
                QCOMPARE(actual, expected);
                for (int y = 0; y < outputSize.height(); ++y)
                    for (int x = 0; x < outputSize.width(); ++x) {
                        const int sx = rect.x() + x * rect.width() / outputSize.width();
                        const int sy = rect.y() + y * rect.height() / outputSize.height();
                        const auto sample = [&](int c) { return int(code(sx, sy, c) >> (componentBits - 8)); };
                        QCOMPARE(actual.pixelColor(x, y), QColor(
                            mask & 0x01U ? sample(bgr ? 2 : 0) : 0,
                            mask & 0x02U ? sample(1) : 0,
                            mask & 0x04U ? sample(bgr ? 0 : 2) : 0,
                            alpha ? sample(3) : 255));
                    }
            }
            QVERIFY(std::equal(original.begin(), original.end(), reader.data()));
        }
    }

    void nativeParallelWritersMatchSingleWorkerRows()
    {
        using Format = GraphicsPixelFormat;
        struct Fixture { Format format; QColor first; };
        const Fixture cases[]{
            {Format::Mono1p, QColor(255, 255, 255)},
            {Format::BGR10p, QColor(150, 90, 105)},
            {Format::BGRa16, QColor(165, 165, 165, 165)},
            {Format::BayerRG8, QColor(165, 165, 165)},
            {Format::BayerRG12p, QColor(90, 128, 165)},
            {kBiColorRgbg8, QColor(165, 165, 165)},
        };

        // Cross even the lightweight parallel threshold and keep odd row tails.
        constexpr int width = 1025, height = 1025;
        for (const auto& entry : cases)
        {
            const int stride = rowBytesFor(pixelLayout(entry.format), width) + 3;
            const auto source = buildNativeImage(entry.format, width, height, stride,
                [&](std::uint8_t* bytes) { std::memset(bytes, 0xa5, static_cast<std::size_t>(stride) * height); });
            const auto handle = publishedImage(source);
            QVERIFY(handle);
            const GraphicsImageReader reader(handle);
            QImage scratch;
            const auto serial = NativeImageConversion::convertGraphicsImageToQImage(reader, scratch, QSize(), 1);
            QVERIFY(!serial.isNull());
            QCOMPARE(serial.pixelColor(0, 0), entry.first);
            const auto parallel = NativeImageConversion::convertGraphicsImageToQImage(reader, scratch, QSize(), 4);
            QCOMPARE(parallel.size(), serial.size());
            QCOMPARE(parallel.format(), serial.format());
            // QImage output padding is not part of the pixel contract.
            const auto rowBytes = static_cast<std::size_t>((width * serial.depth() + 7) / 8);
            for (int y = 0; y < height; ++y)
                QCOMPARE(std::memcmp(serial.constScanLine(y), parallel.constScanLine(y), rowBytes), 0);
        }
    }

    void packedBayerKeepsFixedPixelsAtPreviewThreshold()
    {
        // Distinct low four bits make raw-rounding vs preview-byte averaging observable.
        const std::array<std::uint16_t, 16> codes{
            15, 15, 16, 16, 16, 256, 47, 272, 31, 32, 48, 63, 49, 512, 64, 528};
        const auto source = buildNativeImage(GraphicsPixelFormat::BayerRG12p, 4, 4, 7,
            [&](std::uint8_t* bytes) {
                for (int y = 0; y < 4; ++y)
                {
                    auto* const row = bytes + y * 7;
                    for (int pair = 0; pair < 2; ++pair)
                    {
                        const auto left = codes[y * 4 + pair * 2];
                        const auto right = codes[y * 4 + pair * 2 + 1];
                        row[pair * 3] = static_cast<std::uint8_t>(left);
                        row[pair * 3 + 1] = static_cast<std::uint8_t>((left >> 8) | (right << 4));
                        row[pair * 3 + 2] = static_cast<std::uint8_t>(right >> 4);
                    }
                    row[6] = 0xE7;
                }
            });
        QImage buffer;
        const auto half = NativeImageConversion::convertGraphicsImageToQImage(publishedImage(source), buffer, QSize(2, 2), 1);
        QCOMPARE(half.size(), QSize(2, 2));
        QCOMPARE(half.pixelColor(0, 0), QColor(0, 1, 16));
        QCOMPARE(half.pixelColor(1, 0), QColor(1, 1, 16));
        QCOMPARE(half.pixelColor(0, 1), QColor(1, 2, 24));
        QCOMPARE(half.pixelColor(1, 1), QColor(3, 3, 24));
        // Rows that are too short for 16-bit words are refused, not read as packed ones.
        auto tooShort = source;
        tooShort.format = GraphicsPixelFormat::BayerRG12;
        const auto tooShortHandle = publishedImage(tooShort);
        QVERIFY(!tooShortHandle);
        const GraphicsImageReader tooShortReader(tooShortHandle);
        QVERIFY(NativeImageConversion::convertGraphicsImageToQImage(tooShortReader, buffer, QSize(2, 2), 1).isNull());
        const auto preview = NativeImageConversion::convertGraphicsImageToQImage(publishedImage(source), buffer, QSize(1, 2), 1);
        QCOMPARE(preview.size(), QSize(1, 2));
        QCOMPARE(preview.pixelColor(0, 0), QColor(0, 0, 16));
        QCOMPARE(preview.pixelColor(0, 1), QColor(1, 2, 32));

        const auto plan = ImageDisplayPlan::resolve(publishedImage(source), {});
        const QRect request(3, 1, 1, 2);
        QCOMPARE(NativeImageConversion::normalizedNativeTileRect(publishedImage(source), plan, request), QRect(2, 0, 2, 4));
        const auto tile = NativeImageConversion::convertBayerTile(
            publishedImage(source), plan, request, QSize(1, 2), 1, NativeImageConversion::kAllRgbChannels);
        QCOMPARE(tile.size(), QSize(1, 2));
        // The first tile pixel needs the green sample to the left of its aligned extent.
        QCOMPARE(tile.pixelColor(0, 0), QColor(1, 1, 16));
        QCOMPARE(tile.pixelColor(0, 1), QColor(3, 3, 24));

        const auto one = buildNativeImage(GraphicsPixelFormat::BayerRG12p, 1, 1, 2,
            [](std::uint8_t* bytes) { bytes[0] = 0x50; bytes[1] = 0x0A; });
        const auto isolated = NativeImageConversion::convertGraphicsImageToQImage(publishedImage(one), buffer, QSize(), 1);
        QCOMPARE(isolated.size(), QSize(1, 1));
        QCOMPARE(isolated.pixelColor(0, 0), QColor(165, 0, 0));
    }

    void bayerTilesMatchTheFullConversion_data()
    {
        bayerPixelLabelsPreserveOriginalSamples_data();
    }

    // GE-167: a tile reads the rows of the frame itself, so each of its pixels
    // must equal the same pixel of the whole demosaiced frame, borders included.
    void bayerTilesMatchTheFullConversion()
    {
        QFETCH(int, bits);
        QFETCH(int, alignment);
        QFETCH(int, pattern);
        constexpr int width = 23;
        constexpr int height = 13;
        const auto order = static_cast<Order>(alignment);
        const PixelLayout layout = bayerLayout(pattern, bits, order);
        const int stride = rowBytesFor(layout, width) + 5;
        ImageSamples source;
        source.width = width;
        source.height = height;
        source.format = layout.format;
        source.arrangement = layout.arrangement;
        source.stride = stride;
        source.bytes.assign(static_cast<std::size_t>(stride * height), 0U);
        {
            std::uint32_t state = 2463534242U;
            for (int i = 0; i < stride * height; ++i)
            {
                state ^= state << 13;
                state ^= state >> 17;
                state ^= state << 5;
                source.bytes[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(state >> 24);
            }
            if (order == Order::LowBits)
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                        source.bytes[static_cast<std::size_t>(y * stride + x * 2 + 1)] &=
                            static_cast<std::uint8_t>((1U << (bits - 8)) - 1U);
        }
        const auto handle = publishedImage(source);
        QVERIFY(handle);
        const GraphicsImageReader reader(handle);
        QImage buffer;
        const auto full = NativeImageConversion::convertGraphicsImageToQImage(reader, buffer, QSize(), 1);
        QCOMPARE(full.size(), QSize(width, height));
        const auto plan = ImageDisplayPlan::resolve(reader, {});
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const QColor color = full.pixelColor(x, y);
                QVERIFY(ImageHoverSampler::nativeHoverText(reader, plan, QPoint(x, y)).endsWith(
                    QStringLiteral(" | RGB %1 %2 %3").arg(color.red()).arg(color.green()).arg(color.blue())));
                for (const QSize extent : {QSize(1, 1), QSize(5, 3), QSize(width, height)})
                {
                    const QRect request = QRect(QPoint(x, y), extent).intersected(QRect(0, 0, width, height));
                    const QRect rect = NativeImageConversion::normalizedNativeTileRect(reader, plan, request);
                    const auto tile = NativeImageConversion::convertBayerTile(
                        reader, plan, request, QSize(), 1, NativeImageConversion::kAllRgbChannels);
                    QVERIFY(rect.contains(request));
                    QCOMPARE(tile, full.copy(rect));
                }
            }
    }

    void biColorAndYcbcrKeepFixedPixels()
    {
        using Format = GraphicsPixelFormat;
        const auto bicolor = buildNativeImage(Format::BiColorRGBG8, 4, 3, 9, [](std::uint8_t* bytes) {
            constexpr std::uint8_t rows[]{10,21,52,83,31,42,63,74,255, 91,103,112,125,130,141,152,163,255,
                                          170,181,192,203,214,225,236,247,255};
            std::copy_n(rows, sizeof rows, bytes);
        });
        QImage buffer;
        const auto full = NativeImageConversion::convertGraphicsImageToQImage(publishedImage(bicolor), buffer, QSize(), 1);
        QCOMPARE(full.size(), QSize(4, 3));
        QCOMPARE(full.pixelColor(1, 0), QColor(20, 83, 52));
        QCOMPARE(full.pixelColor(2, 1), QColor(130, 141, 132));
        const auto masked = NativeImageConversion::convertGraphicsImageToQImage(
            publishedImage(bicolor), buffer, QSize(2, 3), 1, 0x05);
        QCOMPARE(masked.pixelColor(1, 0), QColor(31, 0, 57));
        QCOMPARE(masked.pixelColor(1, 1), QColor(130, 0, 132));

        // Exactly the expensive-path parallel threshold, with no row padding.
        constexpr int extent = 512;
        const auto large = buildNativeImage(Format::BiColorRGBG8, extent, extent, extent * 2,
            [](std::uint8_t* bytes) {
                for (int y = 0; y < extent; ++y)
                    for (int sample = 0; sample < extent * 2; ++sample)
                        bytes[y * extent * 2 + sample] = (sample & 1) ? 73 : (sample & 2) ? 181 : 19;
            });
        const auto serial = NativeImageConversion::convertGraphicsImageToQImage(publishedImage(large), buffer, QSize(), 1);
        const auto parallel = NativeImageConversion::convertGraphicsImageToQImage(publishedImage(large), buffer, QSize(), 2);
        QVERIFY(!serial.isNull() && !parallel.isNull());
        QCOMPARE(parallel.pixelColor(extent - 1, extent - 1), QColor(19, 73, 181));
        QCOMPARE(parallel, serial);

        for (bool cbFirst : {false, true})
        {
            const auto format = cbFirst ? Format::YCbCr422_8_CbYCrY : Format::YCbCr422_8;
            const auto ycbcr = buildNativeImage(format, 4, 2, 11, [=](std::uint8_t* bytes) {
                constexpr std::uint8_t rows[]{
                    16,128,235,128,10,240,220,16,255,255,255,
                    100,74,135,174,250,0,20,255,253,253,253};
                std::copy_n(rows, sizeof rows, bytes);
                if (cbFirst)
                    for (int y = 0; y < 2; ++y)
                        for (int i = 0; i < 8; i += 2)
                            std::swap(bytes[y * 11 + i], bytes[y * 11 + i + 1]);
            });
            const auto scaled = NativeImageConversion::convertGraphicsImageToQImage(
                publishedImage(ycbcr), buffer, QSize(5, 3), 1);
            QCOMPARE(scaled.size(), QSize(5, 3));
            QCOMPARE(scaled.pixelColor(2, 0), QColor(235, 235, 235, 255));
            QCOMPARE(scaled.pixelColor(4, 0), QColor(63, 255, 255, 255));
            QCOMPARE(scaled.pixelColor(4, 2), QColor(198, 0, 0, 255));

            const auto plan = ImageDisplayPlan::resolve(publishedImage(ycbcr), {});
            const QRect lastPixel(3, 1, 1, 1);
            QCOMPARE(NativeImageConversion::normalizedNativeTileRect(publishedImage(ycbcr), plan, lastPixel),
                     QRect(2, 1, 2, 1));
            const auto tile = NativeImageConversion::convertNativeTile(publishedImage(ycbcr), plan, lastPixel, QSize(2, 1), {}, 1);
            QCOMPARE(tile.size(), QSize(2, 1));
            QCOMPARE(tile.pixelColor(0, 0), QColor(255, 203, 23, 255));
            QCOMPARE(tile.pixelColor(1, 0), QColor(198, 0, 0, 255));
        }
    }

    // GE-42/D5: odd-size frames demosaic without borrowing another channel.
    void bayerDemosaicKeepsChannelsAtOddEdges()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        ImageSamples source = makeBayerImage(7, 5);
        fillBayerRg8(source, [](const int x, const int y)
        {
            const bool oddX = (x & 1) != 0;
            const bool oddY = (y & 1) != 0;
            return !oddX && !oddY ? 200 : (oddX && oddY ? 50 : 100); // R, B, G
        });
        backend.setImage(publishedImage(source));
        QTRY_VERIFY(backend.nativeTileDisplayed());
        const QImage image = backend.widget()->image();
        QVERIFY(image.width() >= 7 && image.height() >= 5);
        for (int y = 0; y < 5; ++y)
        {
            for (int x = 0; x < 7; ++x)
            {
                QCOMPARE(image.pixelColor(x, y), QColor(200, 100, 50));
            }
        }
    }

    // GE-42/D5: at native zoom every pixel is interpolated per CFA phase
    // instead of repeating one 2x2 cell color.
    void bayerNativeZoomInterpolatesPerPhase()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        ImageSamples source = makeBayerImage(16, 8);
        fillBayerRg8(source, [](const int x, const int) { return 10 * x; });
        backend.setImage(publishedImage(source));
        QTRY_VERIFY(backend.nativeTileDisplayed());
        const QImage image = backend.widget()->image();
        const QRect tileRect = backend.displayedNativeTileRect();
        QCOMPARE(tileRect, QRect(0, 0, source.width, source.height));
        QVERIFY(!image.isNull());
        qInfo() << "Bayer native tile:" << image.size()
                << "image DPR:" << image.devicePixelRatio()
                << "widget DPR:" << backend.widget()->devicePixelRatioF();
        // The tile raster includes zoom and viewport DPR; QImage DPR alone
        // does not describe the mapping from source pixels to raster pixels.
        const auto sourceColor = [&](const int x, const int y)
        {
            return image.pixelColor(
                static_cast<int>((x - tileRect.x() + 0.5) * image.width() / tileRect.width()),
                static_cast<int>((y - tileRect.y() + 0.5) * image.height() / tileRect.height()));
        };
        // (3,0) is G: R is the mean of its left and right R samples (20, 40).
        QCOMPARE(sourceColor(3, 0).red(), 30);
        QCOMPARE(sourceColor(3, 0).green(), 30);
        // (2,0) is R: G is the mean of (1,0), (3,0), and (2,1): 10, 30, 20.
        QCOMPARE(sourceColor(2, 0).green(), 20);
        // Interior R and G samples on a horizontal ramp reproduce the ramp.
        QCOMPARE(sourceColor(4, 2), QColor(40, 40, 40));
        QCOMPARE(sourceColor(5, 2), QColor(50, 50, 50));
        QCOMPARE(sourceColor(5, 3), QColor(50, 50, 50));
        // A 2x2 cell demosaic would give both pixels of a cell the same color.
        QVERIFY(sourceColor(2, 0) != sourceColor(3, 0));
    }

    void liveFramesKeepFullImageHoverReadout()
    {
        ImageViewBackend backend;
        backend.resize(400, 300);
        backend.show();
        backend.setImage(publishedImage(makeNativeImage(GraphicsPixelFormat::RGB8, 640, 480)));

        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view != nullptr);
        QSignalSpy hoverSpy(&backend, &ImageViewBackend::hoverInfoChanged);
        sendMouseMove(view->viewport(), view->viewport()->rect().center());
        QTRY_VERIFY(!hoverSpy.isEmpty());
        QVERIFY(!hoverSpy.last().at(0).toString().isEmpty());

        for (int frame = 0; frame < 3; ++frame)
        {
            hoverSpy.clear();
            backend.setImage(publishedImage(makeNativeImage(GraphicsPixelFormat::RGB8, 640, 480)));
            QTest::qWait(150);
            QCoreApplication::processEvents();
            QVERIFY(!hoverSpy.isEmpty());
            for (const QList<QVariant>& emission : hoverSpy)
            {
                QVERIFY2(!emission.at(0).toString().isEmpty(),
                         "A live full-image frame must not clear the hover readout");
            }
        }
    }

    void liveFramesKeepNativeHoverReadout()
    {
        ImageViewBackend backend;
        prepareManualZoomView(backend);
        backend.setImage(publishedImage(makeBayerImage(800, 600)));
        QTRY_VERIFY(backend.nativeTileDisplayed());

        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view != nullptr);
        QSignalSpy hoverSpy(&backend, &ImageViewBackend::hoverInfoChanged);
        const QPoint pixel = backend.widget()->visibleLogicalRect().center();
        sendMouseMove(view->viewport(), view->mapFromScene(QPointF(pixel) + QPointF(0.5, 0.5)));
        QTRY_VERIFY(!hoverSpy.isEmpty());
        QVERIFY(!hoverSpy.last().at(0).toString().isEmpty());

        // A live source keeps the pointer stationary; replacement frames must
        // republish the readout instead of clearing it.
        for (int frame = 0; frame < 3; ++frame)
        {
            hoverSpy.clear();
            backend.setImage(publishedImage(makeBayerImage(800, 600)));
            QTRY_VERIFY(backend.nativeTileDisplayed());
            QTest::qWait(150);
            QCoreApplication::processEvents();
            QVERIFY(!hoverSpy.isEmpty());
            for (const QList<QVariant>& emission : hoverSpy)
            {
                QVERIFY2(!emission.at(0).toString().isEmpty(),
                         "A live frame must not clear the hover readout");
            }
            QVERIFY(hoverSpy.last().at(0).toString().contains(QStringLiteral(" | RGB ")));
        }
    }

    void hoverRateLimitPublishesTheTrailingPixel()
    {
        ImageViewBackend backend;
        backend.resize(400, 120);
        backend.show();
        QImage image(100, 20, QImage::Format_RGB888);
        image.fill(Qt::black);
        backend.setImage(image);

        auto* view = backend.widget()->findChild<QGraphicsView*>();
        QVERIFY(view != nullptr);
        QSignalSpy hoverSpy(&backend, &ImageViewBackend::hoverInfoChanged);
        sendMouseMove(view->viewport(), view->mapFromScene(QPointF(10.5, 5.5)));
        QTRY_VERIFY(!hoverSpy.isEmpty());
        const int firstCount = hoverSpy.size();
        sendMouseMove(view->viewport(), view->mapFromScene(QPointF(80.5, 5.5)));
        QCOMPARE(hoverSpy.size(), firstCount);
        QTRY_VERIFY_WITH_TIMEOUT(
            hoverSpy.last().at(0).toString().startsWith(QStringLiteral("X80 Y5 | RGB ")),
            250);
        QVERIFY(hoverSpy.size() <= firstCount + 1);
    }

    void movingOverlaysKeepAntialiasingDirtyPadding()
    {
        ImageViewBackend backend;
        const auto* view = backend.widget()->findChild<QGraphicsView*>();

        QVERIFY(view != nullptr);
        QVERIFY(!view->optimizationFlags().testFlag(QGraphicsView::DontAdjustForAntialiasing));
        QCOMPARE(view->viewportUpdateMode(), QGraphicsView::MinimalViewportUpdate);
    }

    void analysisRequestCapturesActiveColorView()
    {
        ImageViewBackend backend;
        QImage image(QSize(2, 1), QImage::Format_RGB888);
        image.fill(Qt::black);
        backend.setImage(image);
        const ImageColorView greenView{ColorLayerModel::RGB, 0x02U};
        backend.setColorView(greenView);

        std::optional<AnalysisRequest> captured;
        connect(&backend,
                &ImageViewBackend::analysisRequestCreated,
                this,
                [&captured](const AnalysisRequest& request)
                {
                    captured = request;
                });

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        backend.widget()->analysisRequestCreated(request);

        QVERIFY(bool(captured));
        QCOMPARE(captured->colorView.model, greenView.model);
        QCOMPARE(captured->colorView.mask, greenView.mask);
    }

    void analysisRequestCapturesRangeField()
    {
        ImageViewBackend backend;
        RangeSamples frame;
        frame.lengthUnit = GraphicsLengthUnit::Millimeter;
        frame.width = 2;
        frame.height = 1;
        frame.zValues = makeSpan<float>({1.0F, 2.0F});
        frame.confidenceValues = makeSpan<float>({0.25F, 0.75F});
        backend.setRangeFrame(publishedRange(frame), RangeFrameChannel::Confidence);

        std::optional<AnalysisRequest> captured;
        connect(&backend,
                &ImageViewBackend::analysisRequestCreated,
                this,
                [&captured](const AnalysisRequest& request)
                {
                    captured = request;
                });

        AnalysisRequest request;
        request.mode = AnalysisMode::Histogram;
        backend.widget()->analysisRequestCreated(request);

        QVERIFY(bool(captured));
        QVERIFY(!captured->sourceKind.has_value());
        QCOMPARE(captured->rangeChannel,
                 std::optional<RangeFrameChannel>(RangeFrameChannel::Confidence));
    }

    void analysisSourceRetainsNativePayload()
    {
        ImageViewBackend backend;
        const ImageSamples source = makeBayerImage(4, 3);
        backend.setImage(publishedImage(source));

        const GraphicsImageHandle captured = backend.analysisSourceNativeImage();
        QVERIFY(bool(captured));
        QCOMPARE(captured->width, source.width);
        QCOMPARE(captured->height, source.height);
        const GraphicsImageReader capturedReader(captured);
        QCOMPARE(capturedReader.stride, source.stride);
        QCOMPARE(imageFormat(captured), GraphicsPixelFormat::BayerRG8);
    }

    void menuActionsKeepTheSelectedRegionIdentity_data()
    {
        QTest::addColumn<bool>("rectangle");
        QTest::addColumn<QString>("action");
        QTest::addColumn<int>("analysisMode");
        QTest::addColumn<int>("removedIndex");
        QTest::newRow("line-measure") << false << QStringLiteral("Measure") << int(AnalysisMode::Measure) << 0;
        QTest::newRow("line-profile") << false << QStringLiteral("Profile") << int(AnalysisMode::LineProfile) << 0;
        QTest::newRow("line-delete") << false << QStringLiteral("Delete") << -1 << 0;
        QTest::newRow("rectangle-histogram") << true << QStringLiteral("Histogram") << int(AnalysisMode::Histogram) << 0;
        QTest::newRow("rectangle-projection") << true << QStringLiteral("Projection") << int(AnalysisMode::ProjectionProfile) << 0;
        QTest::newRow("rectangle-delete") << true << QStringLiteral("Delete") << -1 << 0;
        QTest::newRow("selected-line-removed") << false << QStringLiteral("Measure") << int(AnalysisMode::Measure) << 1;
    }

    void menuActionsKeepTheSelectedRegionIdentity()
    {
        QFETCH(bool, rectangle);
        QFETCH(QString, action);
        QFETCH(int, analysisMode);
        QFETCH(int, removedIndex);
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        QWidget parent;
        LineProfileOverlayController controller(&scene, &view, &parent);
        controller.setImageSize(QSize(100, 100));
        QVector<RoiRecord> regions;
        for (int y : {10, 40, 70})
        {
            AnalysisRegion geometry;
            geometry.shape = rectangle ? AnalysisRegionShape::Rectangle : AnalysisRegionShape::Line;
            if (rectangle) {
                geometry.center = QPointF(30, y);
                geometry.width = 14;
                geometry.height = 8;
            } else {
                geometry.line = QLine(QPoint(20, y), QPoint(40, y));
            }
            const auto created = controller.createRegion(geometry);
            QCOMPARE(created.error, RoiError::None);
            QVERIFY(created.record);
            regions.append(*created.record);
        }
        QVector<AnalysisRequest> requests;
        QVector<std::uint64_t> removedIds;
        controller.setAnalysisRequestCallback([&](AnalysisRequest request) { requests.append(std::move(request)); });
        controller.setRegionRemovedCallback([&](std::uint64_t id) { removedIds.append(id); });

        // A normal host edit removes one of three regions while the real menu
        // is open. The originally hovered middle region and its original slot
        // are ordinary UI targets; the third region remains available throughout.
        const auto chosenId = regions[1].region.id;
        bool hostRemoval = false;
        QVERIFY(selectContextAction(controller, view, action, QPointF(30.5, 40.5), [&] {
            hostRemoval = controller.removeRegion(regions[removedIndex].id).error == RoiError::None;
        }));
        QVERIFY(hostRemoval);
        QVERIFY(!removedIds.isEmpty());
        QCOMPARE(removedIds.front(), regions[removedIndex].region.id);
        if (removedIndex == 1)
        {
            // The selected target is gone, not a request to analyze the whole image.
            QVERIFY(requests.isEmpty());
            QCOMPARE(removedIds.size(), 1);
            QCOMPARE(controller.regions().size(), 2);
        }
        else if (analysisMode == -1)
        {
            QVERIFY(requests.isEmpty());
            QCOMPARE(removedIds.size(), 2);
            QCOMPARE(removedIds.back(), chosenId);
            const auto remaining = controller.regions();
            QCOMPARE(remaining.size(), 1);
            QCOMPARE(remaining.front().region.id, regions[2].region.id);
        }
        else
        {
            QCOMPARE(requests.size(), 1);
            QCOMPARE(requests.front().region.id, chosenId);
            QCOMPARE(static_cast<int>(requests.front().mode), analysisMode);
            QCOMPARE(controller.regions().size(), 2);
        }
        // A menu opened over an empty part of the image still targets the
        // complete image for analysis, independently of the previous menu.
        requests.clear();
        QVERIFY(selectContextAction(controller, view, QStringLiteral("Measure"), QPointF(90, 90)));
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.front().mode, AnalysisMode::Measure);
        QCOMPARE(requests.front().region.id, std::uint64_t(0));
        QCOMPARE(requests.front().region.width, 100.0);
        QCOMPARE(requests.front().region.height, 100.0);
    }

    void roiPopupReturnsBeforeOrdinaryEscape()
    {
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        QWidget menuParent;
        LineProfileOverlayController controller(&scene, &view, &menuParent);
        controller.setImageSize(QSize(40, 30));
        int requests = 0;
        controller.setAnalysisRequestCallback([&](AnalysisRequest) { ++requests; });

        bool escaped = false;
        QTimer::singleShot(0, &controller, [&] {
            if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
                escaped = true;
                QTest::keyClick(menu, Qt::Key_Escape);
            }
        });
        controller.showContextMenu(QPointF(8, 8), view.mapToGlobal(QPoint(10, 10)));
        const bool returnedBeforeEscape = !escaped;
        QVERIFY(QTest::qWaitFor([&] { return escaped && !QApplication::activePopupWidget(); },
                                graphics_test::hangLimitMs));
        QCOMPARE(requests, 0);
        // The context-menu event returns while ordinary selection/cancellation
        // still belongs to the popup, rather than blocking until it closes.
        QVERIFY(returnedBeforeEscape);
    }

    void roiPopupDismissalKeepsOriginalSelection_data()
    {
        QTest::addColumn<QString>("dismissal");
        QTest::newRow("escape") << QStringLiteral("escape");
        QTest::newRow("menu-close") << QStringLiteral("menu-close");
        QTest::newRow("hide-reopen") << QStringLiteral("hide-reopen");
    }

    void roiPopupDismissalKeepsOriginalSelection()
    {
        QFETCH(QString, dismissal);
        ImageViewBackend backend;
        backend.resize(320, 240);
        backend.show();
        QImage image(64, 48, QImage::Format_RGB888);
        image.fill(Qt::black);
        backend.setImage(image);
        auto* widget = backend.widget();
        auto* view = widget->findChild<QGraphicsView*>();
        QVERIFY(view);
        QVERIFY(QTest::qWaitFor([&] { return widget->isVisible(); }, graphics_test::hangLimitMs));

        AnalysisRegion geometry;
        geometry.shape = AnalysisRegionShape::Line;
        geometry.line = QLine(QPoint(10, 20), QPoint(40, 20));
        const auto created = widget->createAnalysisRegion(geometry);
        QCOMPARE(created.error, RoiError::None);
        QVERIFY(created.record);

        QVector<AnalysisRequest> requests;
        connect(widget, &ImageViewWidget::analysisRequestCreated, &backend,
                [&](AnalysisRequest request) { requests.append(std::move(request)); });
        const auto openPopup = [&] {
            const auto point = view->mapFromScene(QPointF(25.5, 20.5));
            QContextMenuEvent event(QContextMenuEvent::Mouse, point,
                                    view->viewport()->mapToGlobal(point));
            QCoreApplication::sendEvent(view->viewport(), &event);
            return waitForContextPopup();
        };
        const auto firstMenu = openPopup();
        QVERIFY(firstMenu);
        if (dismissal == QStringLiteral("escape"))
            QTest::keyClick(firstMenu.data(), Qt::Key_Escape);
        else if (dismissal == QStringLiteral("menu-close"))
            firstMenu->close();
        else
            backend.hide();

        QVERIFY(waitForPopupDismissal(firstMenu));
        QVERIFY(requests.isEmpty());
        QCOMPARE(widget->analysisRegions().size(), 1);
        QCOMPARE(widget->analysisRegions().front().region.id, created.record->region.id);

        if (dismissal == QStringLiteral("hide-reopen")) {
            backend.show();
            QVERIFY(QTest::qWaitFor([&] { return widget->isVisible(); }, graphics_test::hangLimitMs));
        }
        const auto reopened = openPopup();
        QVERIFY(reopened);
        QVERIFY(selectOpenContextAction(reopened, QStringLiteral("Measure")));
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.front().mode, AnalysisMode::Measure);
        QCOMPARE(requests.front().region.id, created.record->region.id);
    }

    void creatingRoiDoesNotRunAnalysis()
    {
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        QWidget menuParent;
        LineProfileOverlayController controller(&scene, &view, &menuParent);
        controller.setImageSize(QSize(20, 20));

        int analysisRequests = 0;
        controller.setAnalysisRequestCallback([&analysisRequests](AnalysisRequest)
        {
            ++analysisRequests;
        });

        QVERIFY(selectContextAction(controller, view, QStringLiteral("Line")));

        controller.handleSceneClick(QPointF(2.0, 2.0), Qt::LeftButton);
        controller.handleSceneClick(QPointF(12.0, 12.0), Qt::LeftButton);

        QCOMPARE(analysisRequests, 0);
    }

    void overlaysUsePixelGeometryAndLineBodyDragStaysScreenSized()
    {
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        view.setTransform(QTransform::fromScale(64.0, 64.0));
        QWidget menuParent;
        LineProfileOverlayController controller(&scene, &view, &menuParent);
        controller.setImageSize(QSize(20, 20));

        std::optional<AnalysisRequest> request;
        controller.setAnalysisRequestCallback([&request](AnalysisRequest value)
        {
            request = std::move(value);
        });

        QVERIFY(selectContextAction(controller, view, QStringLiteral("Line")));
        controller.handleSceneClick(QPointF(2.2, 2.2), Qt::LeftButton);
        controller.handleSceneClick(QPointF(12.2, 2.2), Qt::LeftButton);

        QGraphicsLineItem* lineItem = nullptr;
        for (QGraphicsItem* const item : scene.items())
        {
            if (auto* const line = qgraphicsitem_cast<QGraphicsLineItem*>(item);
                line != nullptr && line->isVisible() && qFuzzyCompare(line->zValue(), 11.0))
            {
                lineItem = line;
                break;
            }
        }
        QVERIFY(lineItem != nullptr);
        QCOMPARE(lineItem->line(), QLineF(2.5, 2.5, 12.5, 2.5));

        controller.handleSceneClick(QPointF(7.5, 2.5), Qt::LeftButton);
        controller.updatePreview(QPointF(8.5, 3.5));
        controller.handleSceneRelease(Qt::LeftButton);
        controller.handleSceneDoubleClick(QPointF(8.5, 3.5), Qt::LeftButton);
        QVERIFY(request.has_value());
        QCOMPARE(request->region.line, QLine(3, 3, 13, 3));

        QVERIFY(selectContextAction(controller, view, QStringLiteral("Rectangle")));
        controller.handleSceneClick(QPointF(4.2, 5.2), Qt::LeftButton);
        controller.updatePreview(QPointF(8.2, 9.2));

        QRectF previewRect;
        for (QGraphicsItem* const item : scene.items())
        {
            if (auto* const rectangle = qgraphicsitem_cast<QGraphicsRectItem*>(item);
                rectangle != nullptr && rectangle->isVisible()
                && qFuzzyCompare(rectangle->zValue(), 11.0))
            {
                previewRect = rectangle->mapRectToScene(rectangle->rect());
                break;
            }
        }
        QCOMPARE(previewRect, QRectF(4.0, 5.0, 5.0, 5.0));

        controller.handleSceneClick(QPointF(8.2, 9.2), Qt::LeftButton);
        QRectF finalRect;
        for (QGraphicsItem* const item : scene.items())
        {
            if (auto* const rectangle = qgraphicsitem_cast<QGraphicsRectItem*>(item);
                rectangle != nullptr && rectangle->isVisible()
                && qFuzzyCompare(rectangle->zValue(), 11.0))
            {
                finalRect = rectangle->mapRectToScene(rectangle->rect());
                break;
            }
        }
        QCOMPARE(finalRect, previewRect);

        controller.handleSceneClick(QPointF(9.0, 10.0), Qt::LeftButton);
        controller.updatePreview(QPointF(12.2, 13.2));
        controller.handleSceneRelease(Qt::LeftButton);
        for (QGraphicsItem* const item : scene.items())
        {
            if (auto* const rectangle = qgraphicsitem_cast<QGraphicsRectItem*>(item);
                rectangle != nullptr && rectangle->isVisible()
                && qFuzzyCompare(rectangle->zValue(), 11.0))
            {
                finalRect = rectangle->mapRectToScene(rectangle->rect());
                break;
            }
        }
        QCOMPARE(finalRect, QRectF(4.0, 5.0, 9.0, 9.0));
    }

    void clearResultsIsSeparateFromClearRois()
    {
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        QWidget menuParent;
        LineProfileOverlayController controller(&scene, &view, &menuParent);
        controller.setImageSize(QSize(20, 20));

        int analysisRequests = 0;
        controller.setAnalysisRequestCallback([&analysisRequests](AnalysisRequest)
        {
            ++analysisRequests;
        });
        int clearResultsRequests = 0;
        controller.setClearResultsCallback([&clearResultsRequests]
        {
            ++clearResultsRequests;
        });
        controller.setAnalysisAvailabilityCallback([] { return true; });

        QVERIFY(selectContextAction(controller, view, QStringLiteral("Line")));

        controller.handleSceneClick(QPointF(2.0, 2.0), Qt::LeftButton);
        controller.handleSceneClick(QPointF(12.0, 12.0), Qt::LeftButton);
        QCOMPARE(analysisRequests, 0);

        QVERIFY(selectContextAction(controller, view, QStringLiteral("Clear ROIs"), QPointF(7.0, 7.0)));
        QCOMPARE(clearResultsRequests, 0);

        QVERIFY(selectContextAction(controller, view, QStringLiteral("Clear Results")));
        QCOMPARE(clearResultsRequests, 1);
    }

    void statusSummaryPropertyMarksNativeTilePath()
    {
        QWidget host;
        GraphicsEngineChrome chrome(&host);
        auto* summary = chrome.statusBar()->findChild<QLabel*>(
            QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QVERIFY(summary->property("performancePath").toString().isEmpty());

        chrome.setNativeTileDisplayed(true);
        QCOMPARE(
            summary->property("performancePath").toString(),
            QStringLiteral("native-tile"));

        chrome.setNativeTileDisplayed(false);
        QVERIFY(summary->property("performancePath").toString().isEmpty());

        chrome.setFitSamplingDisplayed(true);
        QCOMPARE(
            summary->property("performancePath").toString(),
            QStringLiteral("fit-sampling"));
    }

    void toolBarNeverStacksAdjacentSeparators()
    {
        QWidget host;
        GraphicsEngineChrome chrome(&host);
        QAction zoomIn(QStringLiteral("Zoom In"));
        QAction zoomOut(QStringLiteral("Zoom Out"));
        const QList<QAction*> viewActions{&zoomIn, &zoomOut};
        for (const GraphicsDisplayMode mode : {GraphicsDisplayMode::Image2D,
                                               GraphicsDisplayMode::Range2D,
                                               GraphicsDisplayMode::PointCloud3D,
                                               GraphicsDisplayMode::Surface3D})
        {
            chrome.rebuildToolBar(mode, true, viewActions, nullptr);
            const QList<QAction*> actions = chrome.toolBar()->actions();
            for (qsizetype index = 1; index < actions.size(); ++index)
            {
                QVERIFY2(!(actions[index - 1]->isSeparator() && actions[index]->isSeparator()),
                         qPrintable(QStringLiteral("adjacent separators in mode %1")
                                        .arg(static_cast<int>(mode))));
            }
        }
    }

    void rgba32OriginalShowsNeutralStatus()
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(240, 180);
        engine.show();

        GraphicsFrameAssembler builder;
        makeSolidRgba32(256, 256, 17, 123, 231).addTo(builder, "image", "Image");
        engine.setFrame(std::move(builder).publish().value());
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);

        // Page identity is opaque (slot plus serial); the active page is the one the view state names.
        const QString activePageId = QString::fromStdString(engine.viewState().active2DSourceId);
        QVERIFY(!activePageId.isEmpty());
        ImageViewWidget* view = nullptr;
        for (QWidget* page : engine.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
        {
            if (page->property("graphicsSourceId").toString() == activePageId)
            {
                view = page->findChild<ImageViewWidget*>();
                break;
            }
        }
        QVERIFY(view != nullptr);
        view->setFitMode(false);
        view->setZoomFactor(1.0);

        auto* summary = engine.findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QTRY_VERIFY(summary->property("performancePath").toString().isEmpty());
        QCOMPARE(view->image().size(), QSize(256, 256));
        QCOMPARE(view->image().pixelColor(0, 0), QColor(17, 123, 231));

        view->setFitMode(true);
        QTRY_COMPARE(summary->property("performancePath").toString(), QStringLiteral("fit-sampling"));
        QVERIFY(view->image().width() < 256);
        view->setZoomFactor(1.0);
        QTRY_VERIFY(summary->property("performancePath").toString().isEmpty());
        QCOMPARE(view->image().size(), QSize(256, 256));
    }

    void graphicsEngineStatusSummaryTracksNativeTilePath()
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(240, 180);
        engine.show();

        GraphicsFrameAssembler builder;
        makeBayerImage(800, 600).addTo(builder, "image", "Image");
        engine.setFrame(std::move(builder).publish().value());
        QCOMPARE(engine.displayMode(), GraphicsDisplayMode::Image2D);

        // Page identity is opaque (slot plus serial); the active page is the one the view state names.
        const QString activePageId = QString::fromStdString(engine.viewState().active2DSourceId);
        QVERIFY(!activePageId.isEmpty());
        ImageViewWidget* view = nullptr;
        for (QWidget* page : engine.findChildren<QWidget*>(QStringLiteral("GraphicsSourcePage")))
        {
            if (page->property("graphicsSourceId").toString() == activePageId)
            {
                view = page->findChild<ImageViewWidget*>();
                break;
            }
        }
        QVERIFY(view != nullptr);
        view->setFitMode(false);
        view->setZoomFactor(1.0);

        auto* summary = engine.findChild<QLabel*>(QStringLiteral("EngineStatusSummary"));
        QVERIFY(summary != nullptr);
        QTRY_COMPARE(
            summary->property("performancePath").toString(),
            QStringLiteral("native-tile"));

        view->setFitMode(true);
        QTRY_COMPARE(
            summary->property("performancePath").toString(),
            QStringLiteral("fit-sampling"));
    }

    void deferredGridCompletionTracksEachSourceAndHiddenCancellation()
    {
        MultiSourceImageBackend sources;
        sources.resize(640, 240); sources.show();
        GraphicsDisplayOptions options; options.limitToMonitorRefresh = false;
        sources.setDisplayOptions(options);
        sources.setSources({{"a", "A"}, {"b", "B"}});
        sources.setSourceLayout(GraphicsSourceLayout::Grid);
        const auto replace = [&](const QString& id, float value) {
            RangeSamples frame; frame.lengthUnit = GraphicsLengthUnit::Millimeter; frame.width = frame.height = 8;
            frame.zValues = makeSpan<float>(std::vector<float>(64, value));
            sources.setRangeFrame(publishedRange(frame), RangeFrameChannel::Range, id, id);
        };
        replace("a", 1); replace("b", 1);
        bool initial = false;
        sources.whenPresented([&] { initial = true; });
        QTRY_VERIFY(initial);
        ImageViewBackend* a = nullptr;
        ImageViewBackend* b = nullptr;
        for (auto* backend : sources.findChildren<ImageViewBackend*>()) {
            if (backend->property("graphicsSourceId").toString() == "a") a = backend;
            if (backend->property("graphicsSourceId").toString() == "b") b = backend;
        }
        QVERIFY(a && b);
        QSemaphore enteredA, releaseA, enteredB, releaseB;
        a->m_tileScheduler.m_pool.start([&] { enteredA.release(); releaseA.acquire(); });
        b->m_tileScheduler.m_pool.start([&] { enteredB.release(); releaseB.acquire(); });
        const auto unblock = qScopeGuard([&] {
            releaseA.release(); releaseB.release();
            a->m_tileScheduler.m_pool.waitForDone(); b->m_tileScheduler.m_pool.waitForDone();
        });
        QVERIFY(enteredA.tryAcquire(1, graphics_test::hangLimitMs)); QVERIFY(enteredB.tryAcquire(1, graphics_test::hangLimitMs));
        replace("a", 2); replace("b", 2);
        replace("a", 3); replace("b", 3);
        auto completed = std::make_shared<bool>(false);
        sources.whenPresented([completed] { *completed = true; });
        replace("a", 3); // Transfer the Grid waiter to each deferred source.
        releaseA.release();
        QTRY_COMPARE(rangeZData(a->m_rangeHoverFrame)[0], 3.0F);
        QTRY_VERIFY(!a->conversionBusy());
        QVERIFY(!*completed); // b has not presented its requested replacement.

        // a has satisfied that waiter. Newer a revisions must not make it wait again.
        QSemaphore enteredAgain, releaseAgain;
        a->m_tileScheduler.m_pool.start([&] { enteredAgain.release(); releaseAgain.acquire(); });
        const auto unblockAgain = qScopeGuard([&] { releaseAgain.release(); a->m_tileScheduler.m_pool.waitForDone(); });
        QVERIFY(enteredAgain.tryAcquire(1, graphics_test::hangLimitMs));
        replace("a", 4); replace("a", 5);
        releaseB.release();
        QTRY_VERIFY(*completed);
        QVERIFY(a->conversionBusy());

        auto hiddenCompleted = std::make_shared<bool>(false);
        sources.whenPresented([hiddenCompleted] { *hiddenCompleted = true; });
        replace("a", 6);
        sources.setPresentationEnabled(false);
        QTRY_VERIFY(*hiddenCompleted);
    }

    void continuousSourceReplacementsMakePresentationProgress_data()
    {
        QTest::addColumn<bool>("range");
        QTest::addColumn<bool>("monitorPacing");
        QTest::addColumn<bool>("viewportBurst");
        QTest::newRow("native-manual-unlimited") << false << false << false;
        QTest::newRow("native-manual-monitor") << false << true << false;
        QTest::newRow("range-fit-unlimited") << true << false << false;
        QTest::newRow("range-fit-monitor") << true << true << false;
        QTest::newRow("native-viewport-unlimited") << false << false << true;
        QTest::newRow("native-viewport-monitor") << false << true << true;
        QTest::newRow("range-viewport-unlimited") << true << false << true;
        QTest::newRow("range-viewport-monitor") << true << true << true;
    }

    void continuousSourceReplacementsMakePresentationProgress()
    {
        QFETCH(bool, range);
        QFETCH(bool, monitorPacing);
        QFETCH(bool, viewportBurst);
        MultiSourceImageBackend sources;
        sources.resize(320, 240); sources.show();
        GraphicsDisplayOptions options; options.limitToMonitorRefresh = monitorPacing;
        options.imageScalarAutoRange = false;
        options.imageScalarMinimum = 0; options.imageScalarMaximum = 100;
        sources.setDisplayOptions(options);
        RangeImageDisplayOptions rangeOptions;
        rangeOptions.scalarRangeMode = ScalarRangeMode::Fixed;
        rangeOptions.rainbowRanges.height = {0, 40};
        rangeOptions.rainbowRanges.scalar = {0, 40};
        sources.setRangeDisplayOptions(rangeOptions);
        auto* backend = sources.findChild<ImageViewBackend*>();
        QVERIFY(backend);
        if (!range) backend->widget()->setFitMode(false);
        auto& scheduler = backend->m_tileScheduler;
        auto* timer = sources.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
        QVERIFY(timer);
        const auto monitorTick = [&] {
            if (monitorPacing && timer->isActive()) {
                timer->stop();
                QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
            }
        };
        const auto replace = [&](int value) {
            if (range) {
                RangeSamples frame; frame.lengthUnit = GraphicsLengthUnit::Millimeter; frame.width = frame.height = 8;
                frame.zValues = makeSpan<float>(std::vector<float>(64, float(value)));
                sources.setRangeFrame(publishedRange(frame), RangeFrameChannel::Range);
            } else {
                const std::uint32_t sample = value;
                auto image = buildNativeImage(
                    GraphicsPixelFormat::Mono32, 8, 8, 8 * 4,
                    [sample](std::uint8_t* pixels) {
                        for (int pixel = 0; pixel < 64; ++pixel) std::memcpy(pixels + pixel * 4, &sample, 4);
                    });
                sources.setImage(publishedImage(image));
            }
        };
        int shown = 0;
        QVector<std::uint64_t> displayed;
        const auto accept = scheduler.m_accept;
        scheduler.m_accept = [&](const QImage& image, const QRect& rect, NativeTileScheduler::PixelValues labels) {
            if (!accept(image, rect, std::move(labels))) return false;
            ++shown;
            displayed.push_back(backend->m_nativeSourceSerial);
            return true;
        };
        QSignalSpy finished(&scheduler.m_watcher, &QFutureWatcherBase::finished);
        replace(1);
        monitorTick();
        QVector<std::shared_ptr<bool>> completions;
        QSet<QRgb> rasterPixels;
        QRect selectedViewportRect(0, 0, 8, 8);
        for (int cycle = 0; cycle < 6; ++cycle) {
            // The conversion is done, but its GUI completion has not been dispatched.
            // Park its successor so each iteration contains exactly one completion.
            scheduler.m_pool.waitForDone();
            QSemaphore entered, release;
            scheduler.m_pool.start([&] { entered.release(); release.acquire(); });
            const auto unblock = qScopeGuard([&] { release.release(); scheduler.m_pool.waitForDone(); });
            QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
            // Exercise the same request path as pan/zoom, both before and
            // after new source admission. Repeated force requests keep one
            // old-source viewport job pending unless source selection wins.
            const auto viewportRequests = [&] {
                if (viewportBurst)
                    for (int request = 0; request < 4; ++request)
                        backend->requestNativeTile(QRect(0, 0, 8, 8), QSize(8, 8), true);
            };
            if (viewportBurst) {
                backend->widget()->setZoomFactor(64.0 + cycle);
                (void)backend->widget()->setViewportCenter(QPointF(3.5 + cycle * 0.002, 3.5));
            }
            viewportRequests();
            for (int replacement = 0; replacement < 5; ++replacement)
                replace(2 + cycle * 5 + replacement);
            monitorTick();
            viewportRequests();
            auto completion = std::make_shared<bool>(false);
            completions.push_back(completion);
            sources.whenPresented([completion] { *completion = true; });
            QTRY_COMPARE(finished.size(), cycle + 1);
            QVERIFY(!*completion);
            // No quiet producer interval is needed to show the revision already converting.
            QCOMPARE(shown, cycle + 1);
            QVERIFY(!backend->widget()->image().isNull());
            if (viewportBurst) {
                QVERIFY(scheduler.displayedRect().contains(backend->widget()->visibleLogicalRect()));
                // A stale whole-frame request also covers the viewport, so pin
                // the exact crop selected before this conversion started.
                QCOMPARE(scheduler.displayedRect(), selectedViewportRect);
            } else {
                QCOMPARE(backend->widget()->image().size(), QSize(8, 8));
            }
            const QColor pixel = backend->widget()->image().pixelColor(0, 0);
            rasterPixels.insert(pixel.rgba());
            // Viewport activity in the idle/monitor-pacing gap must not take
            // the next worker slot ahead of the waiting source either.
            viewportRequests();
            selectedViewportRect = backend->widget()->visibleLogicalRect().intersected(QRect(0, 0, 8, 8));
            // Admit the latest pending revision while its worker is still parked.
            QCoreApplication::sendPostedEvents(&sources, QEvent::MetaCall);
            monitorTick();
            QVERIFY(scheduler.busy());
        }
        bool presented = false;
        sources.whenPresented([&] { presented = true; });
        QTRY_VERIFY(presented);
        QTRY_VERIFY(!scheduler.busy());
        for (const auto& completion : completions) QTRY_VERIFY(*completion);
        if (viewportBurst) {
            QCOMPARE(scheduler.displayedRect(), selectedViewportRect);
            QVERIFY(scheduler.displayedRect().contains(backend->widget()->visibleLogicalRect()));
        }
        QVERIFY(rasterPixels.size() >= 3);
        QVERIFY(std::is_sorted(displayed.begin(), displayed.end()));
        const auto latest = sources.analysisSourceNativeImage();
        if (range) QCOMPARE(rangeZData(backend->m_rangeHoverFrame)[0], 31.0F);
        if (!range) {
            QVERIFY(latest);
            QCOMPARE(graphicsImageScalarAt(backend->analysisSourceNativeImage(), 0, 0), 31.0);
        }
        // Clear cannot revive the deferred latest source through an idle callback.
        replace(32); replace(33);
        sources.clearData();
        QTRY_VERIFY(!scheduler.busy());
        QVERIFY(!backend->hasDisplayableImage());
    }

    void backendRejectsSupersededTile_data()
    {
        QTest::addColumn<bool>("range");
        QTest::addColumn<bool>("geometryChange");
        QTest::newRow("native-same-size") << false << false;
        QTest::newRow("native-new-size") << false << true;
        QTest::newRow("range-same-size") << true << false;
        QTest::newRow("range-new-size") << true << true;
    }

    void backendRejectsSupersededTile()
    {
        QFETCH(bool, range);
        QFETCH(bool, geometryChange);
        ImageViewBackend backend;
        backend.resize(320, 240); backend.show();
        auto& scheduler = backend.m_tileScheduler;
        QSemaphore entered, release;
        scheduler.m_pool.start([&] { entered.release(); release.acquire(); });
        const auto unblock = qScopeGuard([&] { release.release(); scheduler.m_pool.waitForDone(); });
        QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
        QVector<std::uint64_t> accepted;
        const auto accept = scheduler.m_accept;
        scheduler.m_accept = [&](const QImage& image, const QRect& rect, NativeTileScheduler::PixelValues labels) {
            accepted.push_back(backend.m_nativeSourceSerial);
            return accept(image, rect, std::move(labels));
        };
        const auto replace = [&](int width, int value) {
            if (range) {
                RangeSamples frame; frame.lengthUnit = GraphicsLengthUnit::Millimeter; frame.width = width; frame.height = 8;
                frame.zValues = makeSpan<float>(std::vector<float>(width * 8, float(value)));
                backend.setRangeFrame(publishedRange(frame), RangeFrameChannel::Range);
            } else backend.setImage(publishedImage(makeNativeImage(GraphicsPixelFormat::Mono32, width, 8)));
        };
        backend.widget()->setFitMode(false);
        replace(8, 10);
        QVERIFY(scheduler.busy());
        const auto oldSerial = backend.m_nativeSourceSerial;
        replace(geometryChange ? 12 : 8, 20);
        QVERIFY(backend.m_nativeSourceSerial != oldSerial);
        bool presented = false;
        backend.whenPresented([&] { presented = true; });
        release.release();
        QTRY_VERIFY(presented);
        QTRY_VERIFY(!scheduler.busy());
        QCOMPARE(accepted.size(), 1);
        QCOMPARE(scheduler.displayedSourceSerial(), std::optional<std::uint64_t>(backend.m_nativeSourceSerial));
    }

    void failedTileConversionSettlesAndStartsThePendingTile()
    {
        QObject context;
        int accepted = 0, idle = 0;
        QVector<std::uint64_t> dropped;
        NativeTileScheduler scheduler(&context,
            [&](const QImage&, const QRect&, NativeTileScheduler::PixelValues) { ++accepted; return true; },
            [] {}, [&] { ++idle; });
        scheduler.setDropRevisionCallback(
            [&](const std::uint64_t revision, NativeTileScheduler::DropReason) { dropped.push_back(revision); });
        std::atomic<int> conversions{0};
        scheduler.m_beforeConversionForTest = [&conversions]
        {
            if (++conversions == 1) throw std::bad_alloc();
        };
        NativeTileScheduler::Request request;
        request.source = publishedImage(makeBayerImage(8, 8));
        request.plan = ImageDisplayPlan::resolve(request.source, request.colorView);
        request.sourceRect = QRect(0, 0, 8, 8);
        request.presentationSize = QSize(8, 8);
        request.conversionRevision = 1;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("could not convert an image tile"));
        scheduler.request(request, request.sourceRect, true);
        request.conversionRevision = 2;
        scheduler.request(request, request.sourceRect, true);
        QTRY_COMPARE(idle, 1);
        QCOMPARE(dropped, QVector<std::uint64_t>({1}));
        QCOMPARE(accepted, 1);
        QVERIFY(!scheduler.busy());
    }

    void tileSchedulerRejectsSupersededSource_data()
    {
        QTest::addColumn<bool>("range");
        QTest::newRow("native") << false;
        QTest::newRow("range-first-frame") << true;
    }

    void tileSchedulerRejectsSupersededSource()
    {
        QFETCH(bool, range);
        QObject context;
        std::uint64_t serial = 1;
        int accepted = 0, mapped = 0, idle = 0;
        NativeTileScheduler scheduler(&context,
            [&](const QImage&, const QRect&, NativeTileScheduler::PixelValues) { ++accepted; return true; },
            [] {}, [&] { ++idle; }, [&](const auto&) { ++mapped; }, [&] { return serial; });
        // Park the dedicated worker: all source replacements happen before completion dispatch.
        QSemaphore entered, release;
        scheduler.m_pool.start([&] { entered.release(); release.acquire(); });
        const auto unblock = qScopeGuard([&] { release.release(); scheduler.m_pool.waitForDone(); });
        QVERIFY(entered.tryAcquire(1, graphics_test::hangLimitMs));
        NativeTileScheduler::Request request;
        request.source = publishedImage(makeBayerImage(8, 8));
        request.plan = ImageDisplayPlan::resolve(request.source, request.colorView);
        if (range) {
            RangeSamples frame;
            frame.lengthUnit = GraphicsLengthUnit::Millimeter;
            frame.width = 8; frame.height = 8;
            frame.zValues = makeSpan<float>(std::vector<float>(64, 10));
            request.rangeSource = publishedRange(std::move(frame));
            request.plan = ImageDisplayPlan::resolveRange(request.colorView);
            request.rangeOptions.scalarRangeMode = ScalarRangeMode::FirstFrame;
        }
        request.sourceRect = QRect(0, 0, 8, 8);
        request.presentationSize = QSize(8, 8);
        request.sourceSerial = serial;
        scheduler.request(request, request.sourceRect, true);
        ++serial;
        request.sourceSerial = serial;
        scheduler.request(request, request.sourceRect, true);
        ++serial;
        request.sourceSerial = serial;
        scheduler.request(request, request.sourceRect, true); // Only the latest pending survives.
        release.release();
        QTRY_COMPARE(idle, 1);
        QCOMPARE(accepted, 1);
        QCOMPARE(mapped, range ? 1 : 0);
        QCOMPARE(scheduler.displayedSourceSerial(), std::optional<std::uint64_t>(serial));
        QVERIFY(!scheduler.busy());
        scheduler.request(request, request.sourceRect, true);
        ++serial; // Replacement can arrive before a new viewport request exists.
        QTRY_COMPARE(idle, 2);
        QCOMPARE(accepted, 1);
        QCOMPARE(mapped, range ? 1 : 0);
    }

    void fullResolutionRenderedExportPreservesNativeAnalysis_data()
    {
        QTest::addColumn<int>("format");
        QTest::newRow("unsigned") << int(GraphicsPixelFormat::Mono32);
        QTest::newRow("signed") << int(GraphicsPixelFormat::Data32s);
        QTest::newRow("float") << int(GraphicsPixelFormat::Mono32f);
    }

    void fullResolutionRenderedExportPreservesNativeAnalysis()
    {
        QFETCH(int, format);
        auto image = buildNativeImage(
            GraphicsPixelFormat(format), 4, 1, 16,
            [format](std::uint8_t* data) {
                for (int i = 0; i < 4; ++i) {
                    if (format == int(GraphicsPixelFormat::Mono32f)) {
                        const float value = 10.25F + i * 10; std::memcpy(data + 4 * i, &value, 4);
                    } else {
                        const std::int32_t value = 10 + i * 10; std::memcpy(data + 4 * i, &value, 4);
                    }
                }
            });
        const auto sourceHandle = publishedImage(image);
        ImageViewBackend backend;
        backend.setImage(sourceHandle);
        GraphicsDisplayOptions options;
        options.imageScalarAutoRange = false;
        options.imageScalarMinimum = 0; options.imageScalarMaximum = 100;
        backend.setDisplayOptions(options);
        const auto savedSource = backend.saveImageSource();
        QCOMPARE(savedSource.kind, GraphicsSaveImageKind::NativeImage);
        QVERIFY(savedSource.sourceImage.isNull());
        QCOMPARE(savedSource.render(), backend.renderedSourceImage());
        const auto rendered = backend.renderedSourceImage().copy();
        QCOMPARE(rendered.size(), QSize(4, 1));
        QCOMPARE(rendered.pixelColor(0, 0).red(), 26);
        QCOMPARE(rendered.pixelColor(3, 0).red(), qRound((format == int(GraphicsPixelFormat::Mono32f) ? 40.25 : 40.0) * 255 / 100));
        const auto native = backend.analysisSourceNativeImage();
        QVERIFY(native);
        const GraphicsImageReader nativeReader(native);
        QCOMPARE(std::memcmp(nativeReader.data(), image.bytes.data(), image.bytes.size()), 0);
        QCOMPARE(graphicsImageScalarAt(nativeReader, 0, 0), format == int(GraphicsPixelFormat::Mono32f) ? 10.25 : 10.0);
        options.imageScalarAutoRange = true;
        backend.setDisplayOptions(options);
        const auto automatic = backend.renderedSourceImage().copy();
        QCOMPARE(automatic.pixelColor(0, 0).red(), 0);
        QCOMPARE(automatic.pixelColor(3, 0).red(), 255);
        QVERIFY(automatic != rendered);
    }

    void saveImageSourceDefersQImageAndRangeConversion()
    {
        ImageViewBackend backend;
        QImage image(3, 2, QImage::Format_RGB888);
        image.fill(QColor(12, 34, 56));
        backend.setImage(image);
        const auto imageSource = backend.saveImageSource();
        QCOMPARE(imageSource.kind, GraphicsSaveImageKind::QImageSource);
        QCOMPARE(imageSource.sourceImage, image);
        QCOMPARE(imageSource.render(), backend.renderedSourceImage());

        RangeSamples range;
        range.lengthUnit = GraphicsLengthUnit::Millimeter;
        range.width = range.height = 2;
        range.zValues = makeSpan<float>({1.F, 2.F, 3.F, 4.F});
        backend.setRangeFrame(publishedRange(range), RangeFrameChannel::Range);
        const auto rangeSource = backend.saveImageSource();
        QCOMPARE(rangeSource.kind, GraphicsSaveImageKind::RangeFrameSource);
        QVERIFY(rangeSource.sourceImage.isNull());
        QCOMPARE(rangeSource.render(), backend.renderedSourceImage());
    }

    // A shown callback may synchronously request the next tile.
    void tileSchedulerDefersIdleUntilReentrantRequestIsShown()
    {
        QObject context;
        const ImageSamples source = makeBayerImage(16, 8);
        const auto sourceHandle = publishedImage(source);
        const QRect first(0, 0, 8, 8);
        const QRect next(8, 0, 8, 8);
        const auto tileRequest = [&sourceHandle](const QRect& rect)
        {
            NativeTileScheduler::Request request;
            request.source = sourceHandle;
            request.plan = ImageDisplayPlan::resolve(request.source, request.colorView);
            request.sourceRect = rect;
            request.presentationSize = rect.size();
            request.sourceSerial = 1U;
            return request;
        };
        int shown = 0;
        QVector<QRect> accepted;
        QVector<bool> busyAtIdle;
        NativeTileScheduler* schedulerPointer = nullptr;
        NativeTileScheduler scheduler(
            &context,
            [&accepted](const QImage&, const QRect& rect, NativeTileScheduler::PixelValues)
            {
                accepted.push_back(rect);
                return true;
            },
            [&]()
            {
                if (++shown == 1)
                {
                    schedulerPointer->request(tileRequest(next), next, true);
                }
            },
            [&]() { busyAtIdle.push_back(schedulerPointer->busy()); });
        schedulerPointer = &scheduler;
        scheduler.request(tileRequest(first), first, true);
        QTRY_COMPARE(shown, 2);
        QTRY_VERIFY(!scheduler.busy());
        QCOMPARE(accepted, QVector<QRect>({first, next}));
        QCOMPARE(busyAtIdle, QVector<bool>({false}));
    }

    // GE-48: one running tile, one pending slot where the latest request
    // wins, reuse of a covering tile, and no stale result after invalidate().
    void tileSchedulerKeepsOneRunningAndLatestPendingTile()
    {
        QObject context;
        QVector<QRect> accepted;
        int shown = 0;
        int idle = 0;
        NativeTileScheduler scheduler(
            &context,
            [&accepted](const QImage& image, const QRect& sourceRect, NativeTileScheduler::PixelValues)
            {
                if (image.isNull())
                {
                    return false;
                }
                accepted.push_back(sourceRect);
                return true;
            },
            [&shown]() { ++shown; },
            [&idle]() { ++idle; });

        const ImageSamples source = makeBayerImage(2000, 1500);
        const auto sourceHandle = publishedImage(source);
        const GraphicsImageReader sourceReader(sourceHandle);
        const auto tileRequest = [&sourceHandle, &sourceReader](const QRect& rect)
        {
            NativeTileScheduler::Request request;
            request.source = sourceHandle;
            request.plan = ImageDisplayPlan::resolve(request.source, request.colorView);
            request.sourceRect = NativeImageConversion::normalizedNativeTileRect(sourceReader, request.plan, rect);
            request.presentationSize = request.sourceRect.size();
            request.sourceSerial = 1U;
            return request;
        };
        const QRect a(0, 0, 1200, 900);
        const QRect b(200, 200, 1200, 900);
        const QRect c(400, 400, 1200, 900);
        scheduler.request(tileRequest(a), a, false);
        QVERIFY(scheduler.busy());
        scheduler.request(tileRequest(b), b, false);
        scheduler.request(tileRequest(c), c, false); // replaces b
        QTRY_COMPARE(idle, 1);
        QCOMPARE(accepted, QVector<QRect>({tileRequest(a).sourceRect, tileRequest(c).sourceRect}));
        QCOMPARE(shown, 2);
        QCOMPARE(scheduler.displayedRect(), tileRequest(c).sourceRect);
        QCOMPARE(scheduler.displayedSourceSerial(), std::optional<std::uint64_t>(1U));

        // A view inside the displayed tile at the same scale reuses it.
        const QRect inside(500, 500, 400, 300);
        NativeTileScheduler::Request covered = tileRequest(c);
        scheduler.request(covered, inside, false);
        QVERIFY(!scheduler.busy());
        scheduler.request(covered, inside, true); // forced
        QVERIFY(scheduler.busy());
        QTRY_COMPARE(idle, 2);
        QCOMPARE(accepted.size(), 3);

        // A result that finishes after invalidate() is never shown.
        scheduler.request(tileRequest(a), a, false);
        QVERIFY(scheduler.busy());
        scheduler.invalidate();
        QTRY_COMPARE(idle, 3);
        QCOMPARE(accepted.size(), 3);
        QCOMPARE(scheduler.displayedRect(), tileRequest(c).sourceRect);
        scheduler.forgetDisplayed();
        QVERIFY(scheduler.displayedRect().isNull());
        QVERIFY(!scheduler.displayedSourceSerial());
    }

    void f2aInactive2DBufferReleasePreservesViewportColorFirstFrameAndRois()
    {
        GraphicsViewer engine(GraphicsFrameContext::local());
        engine.resize(800, 600);
        engine.show();
        QVERIFY(QTest::qWaitForWindowExposed(&engine, graphics_test::hangLimitMs));
        GraphicsDisplayOptions pacing = engine.displayOptions();
        pacing.limitToMonitorRefresh = false;
        engine.setDisplayOptions(pacing);

        const auto rangeFrame = [](GraphicsFrameAssembler& builder, const float base) {
            RangeFrame range;
            range.width = 64;
            range.height = 64;
            range.lengthUnit = GraphicsLengthUnit::Millimeter;
            range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
            range.xScale = 0.1;
            range.yScale = 0.1;
            auto z = builder.reserve<float>(64U * 64U).value();
            auto samples = builder.reserve<float>(64U * 64U).value();
            for (std::size_t index = 0; index < 64U * 64U; ++index)
            {
                z.data()[index] = base + static_cast<float>(index % 97U);
                samples.data()[index] = base * 2.0F + static_cast<float>(index % 89U);
            }
            GraphicsResourceSamples rangeSamples(
                builder, "graphics.test.range." + std::to_string(builder.content().sourceComponents.size()),
                {}, 64, 64);
            rangeSamples.add(builder.seal(std::move(z)), GraphicsChannelRole::CoordinateC, range.z.samples);
            rangeSamples.add(builder.seal(std::move(samples)), GraphicsChannelRole::Intensity,
                             range.intensity.samples);
            return range;
        };
        GraphicsFrameAssembler builder;
        builder.addRange("range.a", rangeFrame(builder, 10.0F), "Range A");
        builder.addRange("range.b", rangeFrame(builder, 100.0F), "Range B");
        const GraphicsFrame frame = std::move(builder).publish().value();
        QVERIFY(engine.setFrame(frame).admitted());
        const auto state = engine.viewState();
        QCOMPARE(state.pages.size(), std::size_t(2));
        const QString pageA = QString::fromStdString(state.pages.front().id);
        const QString pageB = QString::fromStdString(state.pages.back().id);
        QVERIFY(engine.setActive2DSource(pageA));

        const auto backendFor = [&engine](const QString& pageId) -> ImageViewBackend* {
            for (ImageViewBackend* backend : engine.findChildren<ImageViewBackend*>())
            {
                if (backend->property("graphicsSourceId").toString() == pageId)
                {
                    return backend;
                }
            }
            return nullptr;
        };
        ImageViewBackend* backendA = backendFor(pageA);
        QVERIFY(backendA != nullptr);

        // FirstFrame pin, non-default channel and color view on tab A.
        RangeImageDisplayOptions firstFrame;
        firstFrame.scalarRangeMode = ScalarRangeMode::FirstFrame;
        engine.setRangeDisplayOptions(firstFrame);
        engine.setActiveChannel(RangeFrameChannel::Intensity);
        QTRY_VERIFY(!backendA->widget()->image().isNull());
        QTRY_VERIFY(backendA->m_resolvedRangeOptions.has_value());
        const RangeImageDisplayOptions pinned = *backendA->m_resolvedRangeOptions;
        ImageColorView colorView = backendA->colorView();
        colorView.mask = 3;
        backendA->setColorView(colorView);
        const ImageColorView colorAfter = backendA->colorView();
        QCOMPARE(colorAfter.mask, 3);

        // Manual zoom, panned center and an ROI on tab A.
        backendA->widget()->setZoomFactor(2.0);
        QVERIFY(backendA->widget()->setViewportCenter(QPointF(24.5, 20.5)));
        const auto viewportBefore = backendA->widget()->viewportState();
        QVERIFY(!viewportBefore.fit);
        AnalysisRegion geometry;
        geometry.shape = AnalysisRegionShape::Rectangle;
        geometry.center = QPointF(24.5, 20.5);
        geometry.width = geometry.height = 8;
        const auto roi = engine.createRoi(pageA, geometry);
        QCOMPARE(roi.error, RoiError::None);
        QVERIFY(roi.record);

        // Switch A -> B: A's converted display buffers are released.
        QVERIFY(engine.setActive2DSource(pageB));
        QVERIFY2(backendA->widget()->image().isNull(),
                 "inactive tab A must drop its displayed raster");
        QVERIFY(!backendA->nativeTileDisplayed());

        // Switch back: viewport, color, channel, FirstFrame pin and ROI survive.
        QVERIFY(engine.setActive2DSource(pageA));
        QTRY_VERIFY(!backendA->widget()->image().isNull());
        // Backing contract at zoom 2: storage stays capped at one sample per
        // source pixel (64x64 source), independent of widget DPR.
        QCOMPARE(backendA->widget()->image().size(), QSize(64, 64));
        const auto viewportAfter = backendA->widget()->viewportState();
        QVERIFY(!viewportAfter.fit);
        QVERIFY(qFuzzyCompare(viewportAfter.zoomPercent, viewportBefore.zoomPercent));
        QVERIFY(std::abs(viewportAfter.centerX - viewportBefore.centerX) < 1.0);
        QVERIFY(std::abs(viewportAfter.centerY - viewportBefore.centerY) < 1.0);
        // Independent logical expectations (not merely before/after equality):
        // zoom 2.0 set above is 200%. The 64x64 source displayed at zoom 2
        // (128x128 logical px) fits inside the backend viewport, so the
        // requested pan (24.5, 20.5) is not realizable: the clamped center is
        // the source center (32, 32) on both sides of the tab switch, within
        // one logical unit of Qt pixel-center rounding. The ROI above still
        // carries exactly its requested center (24.5, 20.5).
        QVERIFY2(backendA->widget()->size().width() >= 128
                     && backendA->widget()->size().height() >= 128,
                 qPrintable(QStringLiteral("64x64 source at zoom 2 must fit the logical viewport (%1x%2) for the centered expectation")
                                .arg(backendA->widget()->size().width())
                                .arg(backendA->widget()->size().height())));
        QVERIFY2(std::abs(viewportBefore.zoomPercent - 200.0) < 0.01
                     && std::abs(viewportAfter.zoomPercent - 200.0) < 0.01,
                 qPrintable(QStringLiteral("zoomPercent before %1 / after %2 != independent 200")
                                .arg(viewportBefore.zoomPercent).arg(viewportAfter.zoomPercent)));
        QVERIFY2(std::abs(viewportBefore.centerX - 32.0) < 1.0
                     && std::abs(viewportBefore.centerY - 32.0) < 1.0
                     && std::abs(viewportAfter.centerX - 32.0) < 1.0
                     && std::abs(viewportAfter.centerY - 32.0) < 1.0,
                 qPrintable(QStringLiteral("center before (%1,%2) / after (%3,%4) != centered source (32,32) within rounding")
                                .arg(viewportBefore.centerX).arg(viewportBefore.centerY)
                                .arg(viewportAfter.centerX).arg(viewportAfter.centerY)));
        QCOMPARE(backendA->colorView().model, colorAfter.model);
        QCOMPARE(backendA->colorView().mask, colorAfter.mask);
        QCOMPARE(backendA->m_rangeHoverChannel, RangeFrameChannel::Intensity);
        QVERIFY(backendA->m_resolvedRangeOptions.has_value());
        QVERIFY(*backendA->m_resolvedRangeOptions == pinned);
        const auto rois = engine.roiRecords(pageA);
        QVERIFY(rois.has_value());
        QCOMPARE(rois->size(), 1);
        QCOMPARE(rois->front().id, roi.record->id);
        QCOMPARE(rois->front().region.center, roi.record->region.center);

        // #872 D: in a fresh offscreen process with QT_SCALE_FACTOR set before
        // QApplication creation and GRAPHICSENGINE_TEST_EXPECT_DPR matching it,
        // the realized widget DPR must equal the requested numeric scale, the
        // logical zoom/center above stay independent of that scale, and the
        // presented backing is sized at the requested scale.
        const auto expectedDpr = expectedDevicePixelRatio();
        QVERIFY2(expectedDpr.error.isEmpty(), qPrintable(expectedDpr.error));
        if (expectedDpr.requested)
        {
            const qreal widgetDpr = backendA->widget()->devicePixelRatioF();
            QVERIFY2(qAbs(widgetDpr - expectedDpr.value) < 0.01,
                     qPrintable(QStringLiteral("widget DPR %1 != expected %2")
                                    .arg(widgetDpr).arg(expectedDpr.value)));
            const QSize backing = backendA->widget()->image().size();
            const QRectF visible = backendA->widget()->visibleLogicalRect();
            const QSize renderedBacking = backendA->widget()->grab().size();
            const QSize logicalWidgetSize = backendA->widget()->size();
            QVERIFY2(qAbs(renderedBacking.width() - logicalWidgetSize.width() * expectedDpr.value) <= 1.0
                         && qAbs(renderedBacking.height() - logicalWidgetSize.height() * expectedDpr.value) <= 1.0,
                     qPrintable(QStringLiteral("rendered backing %1x%2 != logical %3x%4 at DPR %5")
                                    .arg(renderedBacking.width()).arg(renderedBacking.height())
                                    .arg(logicalWidgetSize.width()).arg(logicalWidgetSize.height())
                                    .arg(expectedDpr.value)));
            qInfo("f2a DPR evidence: expected %f, widget DPR %f, zoomPercent %f, center (%f,%f), "
                  "visible logical %fx%f, backing image %dx%d, rendered backing %dx%d, logical widget %dx%d",
                  expectedDpr.value, widgetDpr, viewportAfter.zoomPercent,
                  viewportAfter.centerX, viewportAfter.centerY,
                  visible.width(), visible.height(), backing.width(), backing.height(),
                  renderedBacking.width(), renderedBacking.height(),
                  logicalWidgetSize.width(), logicalWidgetSize.height());
        }
    }

    void f3TakeAndAttachSourcePagePreservesRoisViewportColorFirstFrameAndBacking()
    {
        MultiSourceImageBackend hostA;
        MultiSourceImageBackend hostB;
        hostA.resize(800, 600);
        hostB.resize(800, 600);
        hostA.show();
        hostB.show();
        QVERIFY(QTest::qWaitForWindowExposed(&hostA, graphics_test::hangLimitMs));
        QVERIFY(QTest::qWaitForWindowExposed(&hostB, graphics_test::hangLimitMs));
        GraphicsDisplayOptions pacing;
        pacing.limitToMonitorRefresh = false;
        hostA.setDisplayOptions(pacing);
        hostB.setDisplayOptions(pacing);
        hostA.setRangeSourcesVisible(true);
        hostB.setRangeSourcesVisible(true);

        const auto backendFor = [](MultiSourceImageBackend& host, const QString& pageId) -> ImageViewBackend* {
            for (ImageViewBackend* backend : host.findChildren<ImageViewBackend*>())
            {
                if (backend->property("graphicsSourceId").toString() == pageId)
                {
                    return backend;
                }
            }
            return nullptr;
        };
        const auto waitPresented = [](MultiSourceImageBackend& host) {
            bool presented = false;
            host.whenPresented([&presented] { presented = true; });
            QTRY_VERIFY(presented);
        };

        // Page page.1.1: Range with a shared backing frame; page.1.2: Image sibling.
        auto rangeShared = std::make_shared<RangeSamples>();
        rangeShared->lengthUnit = GraphicsLengthUnit::Millimeter;
        rangeShared->width = 64;
        rangeShared->height = 64;
        rangeShared->xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
        rangeShared->xScale = 0.1;
        rangeShared->yScale = 0.1;
        {
            std::vector<float> z(64U * 64U);
            std::vector<float> samples(64U * 64U);
            for (std::size_t index = 0; index < z.size(); ++index)
            {
                z[index] = 10.0F + static_cast<float>(index % 97U);
                samples[index] = 20.0F + static_cast<float>(index % 89U);
            }
            rangeShared->zValues = makeSpan<float>(std::move(z));
            rangeShared->intensityValues = makeSpan<float>(std::move(samples));
        }
        const GraphicsRangeHandle originalRange = publishedRange(*rangeShared);
        hostA.setRangeFrame(originalRange, RangeFrameChannel::Range, QStringLiteral("page.1.1"), QStringLiteral("Range A"));
        hostA.setImage(publishedImage(makeSolidRgba32(64, 64, 200, 40, 80)), QStringLiteral("page.1.2"), QStringLiteral("Image B"));
        waitPresented(hostA);
        QCOMPARE(hostA.activeSource(), QStringLiteral("page.1.1"));

        ImageViewBackend* backendA = backendFor(hostA, QStringLiteral("page.1.1"));
        QVERIFY(backendA != nullptr);
        ImageViewWidget* const originalWidget = backendA->widget();
        QVERIFY(originalWidget != nullptr);

        // FirstFrame pin, non-default channel and color view on page.1.1.
        RangeImageDisplayOptions firstFrame;
        firstFrame.scalarRangeMode = ScalarRangeMode::FirstFrame;
        hostA.setRangeDisplayOptions(firstFrame, QStringLiteral("page.1.1"));
        hostA.setRangeChannel(RangeFrameChannel::Intensity, QStringLiteral("page.1.1"));
        waitPresented(hostA);
        QTRY_VERIFY(backendA->m_resolvedRangeOptions.has_value());
        const RangeImageDisplayOptions pinned = *backendA->m_resolvedRangeOptions;
        QCOMPARE(backendA->m_rangeHoverChannel, RangeFrameChannel::Intensity);
        ImageColorView colorView = backendA->colorView();
        colorView.mask = 3;
        backendA->setColorView(colorView);
        const ImageColorView colorAfter = backendA->colorView();
        QCOMPARE(colorAfter.mask, 3);

        // Manual zoom (not fit), panned center and a created ROI on page.1.1.
        backendA->widget()->setFitMode(false);
        backendA->widget()->setZoomFactor(2.0);
        QVERIFY(backendA->widget()->setViewportCenter(QPointF(24.5, 20.5)));
        const auto viewportBefore = backendA->widget()->viewportState();
        QVERIFY(!viewportBefore.fit);
        AnalysisRegion geometry;
        geometry.shape = AnalysisRegionShape::Rectangle;
        geometry.center = QPointF(24.5, 20.5);
        geometry.width = geometry.height = 8;
        const auto roi = backendA->widget()->createAnalysisRegion(geometry);
        QCOMPARE(roi.error, RoiError::None);
        QVERIFY(roi.record.has_value());
        const QString roiRecordId = roi.record->id;
        const auto roisBefore = hostA.analysisRegions(QStringLiteral("page.1.1"));
        QCOMPARE(roisBefore.size(), 1);
        QCOMPARE(roisBefore.front().id, roi.record->region.id);

        const auto assertPreserved = [&](MultiSourceImageBackend& host) {
            QCOMPARE(backendFor(host, QStringLiteral("page.1.1")), backendA);
            QCOMPARE(backendA->widget(), originalWidget);
            QVERIFY(!backendA->widget()->isFitMode());
            const auto viewportAfter = backendA->widget()->viewportState();
            QVERIFY(!viewportAfter.fit);
            QVERIFY(qFuzzyCompare(viewportAfter.zoomPercent, viewportBefore.zoomPercent));
            QVERIFY(std::abs(viewportAfter.centerX - viewportBefore.centerX) < 1.0);
            QVERIFY(std::abs(viewportAfter.centerY - viewportBefore.centerY) < 1.0);
            QCOMPARE(backendA->colorView().model, colorAfter.model);
            QCOMPARE(backendA->colorView().mask, colorAfter.mask);
            QCOMPARE(backendA->m_rangeHoverChannel, RangeFrameChannel::Intensity);
            QVERIFY(backendA->m_resolvedRangeOptions.has_value());
            QVERIFY(*backendA->m_resolvedRangeOptions == pinned);
            QCOMPARE(backendA->m_rangeHoverFrame, originalRange);
            const auto widgetRegions = backendA->widget()->analysisRegions();
            QCOMPARE(widgetRegions.size(), 1);
            QCOMPARE(widgetRegions.front().id, roiRecordId);
            const auto hostRegions = host.analysisRegions(QStringLiteral("page.1.1"));
            QCOMPARE(hostRegions.size(), 1);
            QCOMPARE(hostRegions.front().id, roi.record->region.id);
        };

        // Take page.1.1 out of hostA: zero-copy backing, hostA stays healthy on page.1.2.
        auto detached = hostA.takeSourcePage(QStringLiteral("page.1.1"));
        QVERIFY(detached.has_value());
        QCOMPARE(detached->id, QStringLiteral("page.1.1"));
        QVERIFY(detached->page != nullptr);
        QCOMPARE(detached->backend, backendA);
        QCOMPARE(detached->latestRangeFrame, originalRange);
        QCOMPARE(detached->latestRangeChannel, RangeFrameChannel::Intensity);
        QVERIFY(!hostA.hasSourcePage(QStringLiteral("page.1.1")));
        QVERIFY(hostA.hasSourcePage(QStringLiteral("page.1.2")));
        hostA.setRangeSourcesVisible(false);
        hostA.setActiveSource(QStringLiteral("page.1.2"));
        QCOMPARE(hostA.activeSource(), QStringLiteral("page.1.2"));
        QCoreApplication::processEvents();
        QVERIFY(hostA.hasDisplayableImage());

        // Attach intact to hostB and activate: no reallocation, exact state preservation.
        QVERIFY(hostB.attachSourcePage(std::move(*detached)));
        QVERIFY(detached->page == nullptr);
        QVERIFY(detached->backend == nullptr);
        QVERIFY(hostB.hasSourcePage(QStringLiteral("page.1.1")));
        hostB.setActiveSource(QStringLiteral("page.1.1"));
        QTRY_VERIFY(!backendA->widget()->image().isNull());
        QCoreApplication::processEvents();
        assertPreserved(hostB);
        QVERIFY(hostB.analysisRangeChannel().has_value());
        QCOMPARE(*hostB.analysisRangeChannel(), RangeFrameChannel::Intensity);

        // Transfer back to hostA and assert identical preservation again.
        auto detachedBack = hostB.takeSourcePage(QStringLiteral("page.1.1"));
        QVERIFY(detachedBack.has_value());
        QCOMPARE(detachedBack->latestRangeFrame, originalRange);
        QVERIFY(!hostB.hasSourcePage(QStringLiteral("page.1.1")));
        QVERIFY(hostA.attachSourcePage(std::move(*detachedBack)));
        QVERIFY(hostA.hasSourcePage(QStringLiteral("page.1.1")));
        hostA.setRangeSourcesVisible(true);
        hostA.setActiveSource(QStringLiteral("page.1.1"));
        QTRY_VERIFY(!backendA->widget()->image().isNull());
        QCoreApplication::processEvents();
        assertPreserved(hostA);
    }

    void f3TakeSourcePageTwoPhaseReentrancy()
    {
        const auto focusedBackend = [](MultiSourceImageBackend& host, const QString& pageId) -> ImageViewBackend* {
            for (ImageViewBackend* backend : host.findChildren<ImageViewBackend*>())
            {
                if (backend->property("graphicsSourceId").toString() == pageId)
                {
                    return backend;
                }
            }
            return nullptr;
        };
        const auto makePresentedHost = []() -> MultiSourceImageBackend* {
            auto* host = new MultiSourceImageBackend();
            host->resize(800, 600);
            GraphicsDisplayOptions pacing;
            pacing.limitToMonitorRefresh = false;
            host->setDisplayOptions(pacing);
            host->show();
            Q_ASSERT(QTest::qWaitForWindowExposed(host, graphics_test::hangLimitMs));
            host->setImage(publishedImage(makeSolidRgba32(64, 64, 200, 40, 80)), QStringLiteral("page.1.1"), QStringLiteral("Range A"));
            host->setImage(publishedImage(makeSolidRgba32(64, 64, 40, 200, 80)), QStringLiteral("page.1.2"), QStringLiteral("Image B"));
            bool presented = false;
            host->whenPresented([&presented] { presented = true; });
            for (int attempt = 0; attempt < 1000 && !presented; ++attempt)
            {
                QCoreApplication::processEvents();
                QTest::qWait(5);
            }
            Q_ASSERT(presented);
            host->setActiveSource(QStringLiteral("page.1.1"));
            return host;
        };

        // Main discipline: every synchronous callback observes the page already detached,
        // the pending target cancellation settles exactly once, and a backend waiter
        // drained by the page hide runs exactly once after detachment.
        {
            std::unique_ptr<MultiSourceImageBackend> host(makePresentedHost());
            ImageViewBackend* backendA = focusedBackend(*host, QStringLiteral("page.1.1"));
            QVERIFY(backendA != nullptr);
            bool sawDetachedActive = false;
            bool sawDetachedWidgetWaiter = false;
            int widgetWaiterCount = 0;
            connect(host.get(), &MultiSourceImageBackend::activeSourceChanged, host.get(),
                    [&](const QString& activeId) {
                        if (activeId != QStringLiteral("page.1.2")) return;
                        sawDetachedActive = !host->hasSourcePage(QStringLiteral("page.1.1"));
                    });
            backendA->whenPresented([&] {
                ++widgetWaiterCount;
                sawDetachedWidgetWaiter = !host->hasSourcePage(QStringLiteral("page.1.1"));
            });
            // Pending target: suspend, queue a fresh payload, observe its exact serial.
            host->setPresentationSuspended(true);
            host->setImage(publishedImage(makeSolidRgba32(64, 64, 10, 20, 30)), QStringLiteral("page.1.1"), QStringLiteral("Range A"));
            bool callbackRan = false;
            bool sawDetachedCancelled = false;
            int cancelledCount = 0;
            host->observeTarget(QStringLiteral("page.1.1"), host->targetSerial(QStringLiteral("page.1.1")),
                                [&](graphics::SourceContributionTracker::TargetState state) {
                                    if (state != graphics::SourceContributionTracker::TargetState::Cancelled) return;
                                    ++cancelledCount;
                                    callbackRan = true;
                                    sawDetachedCancelled = !host->hasSourcePage(QStringLiteral("page.1.1"));
                                });
            auto detached = host->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            QVERIFY(sawDetachedActive);
            QCOMPARE(widgetWaiterCount, 1);
            QVERIFY(sawDetachedWidgetWaiter);
            QTRY_VERIFY(callbackRan);
            QCOMPARE(cancelledCount, 1);
            QVERIFY(sawDetachedCancelled);
            QVERIFY(!host->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(host->hasSourcePage(QStringLiteral("page.1.2")));
            QCoreApplication::processEvents();
            QCOMPARE(widgetWaiterCount, 1);
            QCOMPARE(cancelledCount, 1);
        }

        // Reentrant clearData() from the active-source settlement callback: the take
        // still returns its page and the host stays usable afterwards.
        {
            std::unique_ptr<MultiSourceImageBackend> host(makePresentedHost());
            bool acted = false;
            connect(host.get(), &MultiSourceImageBackend::activeSourceChanged, host.get(),
                    [&](const QString& activeId) {
                        if (acted || activeId != QStringLiteral("page.1.2")) return;
                        acted = true;
                        host->clearData();
                    });
            auto detached = host->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            QVERIFY(acted);
            QVERIFY(!host->hasDisplayableImage());
            host->setImage(publishedImage(makeSolidRgba32(32, 32, 1, 2, 3)), QStringLiteral("page.1.2"), QStringLiteral("Image B"));
            bool presented = false;
            host->whenPresented([&presented] { presented = true; });
            QTRY_VERIFY(presented);
            QVERIFY(host->hasDisplayableImage());
        }

        // Reentrant removeSource() of the sibling during settlement.
        {
            std::unique_ptr<MultiSourceImageBackend> host(makePresentedHost());
            bool acted = false;
            connect(host.get(), &MultiSourceImageBackend::activeSourceChanged, host.get(),
                    [&](const QString& activeId) {
                        if (acted || activeId != QStringLiteral("page.1.2")) return;
                        acted = true;
                        host->removeSource(QStringLiteral("page.1.2"));
                    });
            auto detached = host->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            QVERIFY(acted);
            QVERIFY(!host->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(!host->hasSourcePage(QStringLiteral("page.1.2")));
            host->setImage(publishedImage(makeSolidRgba32(32, 32, 9, 9, 9)), QStringLiteral("page.1.2"), QStringLiteral("Image B"));
            QVERIFY(host->hasSourcePage(QStringLiteral("page.1.2")));
        }

        // Reentrant setImage() replacement of the sibling during settlement.
        {
            std::unique_ptr<MultiSourceImageBackend> host(makePresentedHost());
            bool acted = false;
            connect(host.get(), &MultiSourceImageBackend::activeSourceChanged, host.get(),
                    [&](const QString& activeId) {
                        if (acted || activeId != QStringLiteral("page.1.2")) return;
                        acted = true;
                        host->setImage(publishedImage(makeSolidRgba32(32, 32, 77, 88, 99)), QStringLiteral("page.1.2"), QStringLiteral("Image B2"));
                    });
            auto detached = host->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            QVERIFY(acted);
            QVERIFY(host->hasSourcePage(QStringLiteral("page.1.2")));
            bool presented = false;
            host->whenPresented([&presented] { presented = true; });
            QTRY_VERIFY(presented);
            QVERIFY(host->hasDisplayableImage());
        }

        // Attach-side reparent/property reentrancy (#864 PR #867 P0): synchronous
        // ParentChange or DynamicPropertyChange destroying the destination host,
        // the page's backend, or installing a competing page with the same ID must
        // abort safely without touching invalidated objects or leaking orphans.
        struct LambdaEventFilter final : QObject
        {
            QEvent::Type triggerType;
            std::function<void()> action;
            bool fired = false;
            LambdaEventFilter(QEvent::Type type, std::function<void()> fn)
                : triggerType(type), action(std::move(fn)) {}
            bool eventFilter(QObject* watched, QEvent* event) override
            {
                if (!fired && event->type() == triggerType)
                {
                    fired = true;
                    if (action) action();
                }
                return QObject::eventFilter(watched, event);
            }
        };

        // (a) Target host destroyed synchronously during setProperty() DynamicPropertyChange
        //     (page detached first so Qt finishes delivering the event to a live receiver,
        //     leaving attachSourcePage facing a destroyed `this` before installEventFilter).
        {
            std::unique_ptr<MultiSourceImageBackend> src(makePresentedHost());
            auto* dest = new MultiSourceImageBackend();
            const QPointer<MultiSourceImageBackend> destGuard(dest);
            dest->resize(800, 600);
            dest->show();
            QVERIFY(QTest::qWaitForWindowExposed(dest, graphics_test::hangLimitMs));
            auto detached = src->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            const QPointer<QWidget> pageGuard(detached->page.data());
            LambdaEventFilter destroyDestOnPropChange(QEvent::DynamicPropertyChange, [&dest, pageGuard]() {
                if (pageGuard != nullptr) pageGuard->setParent(nullptr);
                delete dest;
                dest = nullptr;
            });
            detached->page->setProperty("graphicsSourceId", QStringLiteral("in-transit"));
            detached->page->installEventFilter(&destroyDestOnPropChange);
            QVERIFY(!dest->attachSourcePage(std::move(*detached)));
            QVERIFY(destroyDestOnPropChange.fired);
            QVERIFY(destGuard == nullptr);
            QVERIFY(pageGuard == nullptr);
        }

        // (a2) Page detached/closed back to parentless during setParent() ParentChange.
        {
            std::unique_ptr<MultiSourceImageBackend> src(makePresentedHost());
            std::unique_ptr<MultiSourceImageBackend> dest(makePresentedHost());
            dest->removeSource(QStringLiteral("page.1.1"));
            auto detached = src->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            const QPointer<QWidget> pageGuard(detached->page.data());
            LambdaEventFilter unparentOnReparent(QEvent::ParentChange, [pageGuard]() {
                if (pageGuard != nullptr) pageGuard->setParent(nullptr);
            });
            detached->page->installEventFilter(&unparentOnReparent);
            QVERIFY(!dest->attachSourcePage(std::move(*detached)));
            QVERIFY(unparentOnReparent.fired);
            QVERIFY(!dest->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(pageGuard == nullptr);
            QVERIFY(dest->hasSourcePage(QStringLiteral("page.1.2")));
        }

        // (b) Backend destroyed during ParentChange while destination host stays alive.
        {
            std::unique_ptr<MultiSourceImageBackend> src(makePresentedHost());
            std::unique_ptr<MultiSourceImageBackend> dest(makePresentedHost());
            dest->removeSource(QStringLiteral("page.1.1"));
            auto detached = src->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            const QPointer<QWidget> pageGuard(detached->page.data());
            ImageViewBackend* const rawBackend = detached->backend;
            LambdaEventFilter destroyBackendOnReparent(QEvent::ParentChange, [rawBackend]() {
                delete rawBackend;
            });
            detached->page->installEventFilter(&destroyBackendOnReparent);
            QVERIFY(!dest->attachSourcePage(std::move(*detached)));
            QVERIFY(destroyBackendOnReparent.fired);
            QVERIFY(!dest->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(pageGuard == nullptr);
            QVERIFY(dest->hasSourcePage(QStringLiteral("page.1.2")));
        }

        // (c) Competing page installed for the same ID during DynamicPropertyChange.
        {
            std::unique_ptr<MultiSourceImageBackend> src(makePresentedHost());
            std::unique_ptr<MultiSourceImageBackend> dest(makePresentedHost());
            dest->removeSource(QStringLiteral("page.1.1"));
            auto detached = src->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            const QPointer<QWidget> pageGuard(detached->page.data());
            LambdaEventFilter competeOnPropChange(QEvent::DynamicPropertyChange, [&dest]() {
                dest->setImage(publishedImage(makeSolidRgba32(32, 32, 11, 22, 33)),
                               QStringLiteral("page.1.1"), QStringLiteral("Competing"));
            });
            detached->page->setProperty("graphicsSourceId", QStringLiteral("in-transit"));
            detached->page->installEventFilter(&competeOnPropChange);
            QVERIFY(!dest->attachSourcePage(std::move(*detached)));
            QVERIFY(competeOnPropChange.fired);
            QVERIFY(pageGuard == nullptr);
            QVERIFY(dest->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(focusedBackend(*dest, QStringLiteral("page.1.1")) != nullptr);
        }

        // (d) Post-publication failure during rebuildLayout(): backend destroyed
        //     after entry publication in m_sources while host stays alive and the
        //     pointer sits directly over the page (verifying arrangeLayoutPages aborts
        //     before restoreHoverUnderPointer() touches entry.backend, and lower-level
        //     rollback removes ONLY our failed entry so page.1.1 can be re-registered).
        {
            std::unique_ptr<MultiSourceImageBackend> src(makePresentedHost());
            std::unique_ptr<MultiSourceImageBackend> dest(makePresentedHost());
            dest->removeSource(QStringLiteral("page.1.1"));
            dest->removeSource(QStringLiteral("page.1.2"));
            // Position dest directly under the current global cursor so page->rect()
            // contains mapFromGlobal(QCursor::pos()) without needing OS cursor-warp rights.
            const QPoint cursorGlobal = QCursor::pos();
            dest->move(cursorGlobal - QPoint(dest->width() / 2, dest->height() / 2));
            QCoreApplication::processEvents();
            auto detached = src->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            const QPointer<QWidget> pageGuard(detached->page.data());
            ImageViewBackend* const rawBackend = detached->backend;
            LambdaEventFilter destroyBackendInRebuild(QEvent::ShowToParent, [rawBackend]() {
                delete rawBackend;
            });
            detached->page->installEventFilter(&destroyBackendInRebuild);
            QVERIFY(!dest->attachSourcePage(std::move(*detached)));
            QVERIFY(destroyBackendInRebuild.fired);
            QVERIFY(!dest->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(pageGuard == nullptr);
            // Re-registering page.1.1 afterwards must succeed cleanly.
            dest->setImage(publishedImage(makeSolidRgba32(32, 32, 44, 55, 66)),
                           QStringLiteral("page.1.1"), QStringLiteral("Recovered"));
            QVERIFY(dest->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(focusedBackend(*dest, QStringLiteral("page.1.1")) != nullptr);
        }

        // (d2) Title-label event during arrangeLayoutPages invalidates the backend
        //      before addWidget/show/restoreHoverUnderPointer: arrangeLayoutPages
        //      re-resolves and aborts cleanly, and attachSourcePage rolls back.
        {
            std::unique_ptr<MultiSourceImageBackend> src(makePresentedHost());
            std::unique_ptr<MultiSourceImageBackend> dest(makePresentedHost());
            dest->removeSource(QStringLiteral("page.1.1"));
            dest->removeSource(QStringLiteral("page.1.2"));
            const QPoint cursorGlobal = QCursor::pos();
            dest->move(cursorGlobal - QPoint(dest->width() / 2, dest->height() / 2));
            QCoreApplication::processEvents();
            auto detached = src->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            QVERIFY(detached->titleLabel != nullptr);
            detached->titleLabel->show();
            const QPointer<QWidget> pageGuard(detached->page.data());
            ImageViewBackend* const rawBackend = detached->backend;
            LambdaEventFilter destroyBackendOnTitleHide(QEvent::HideToParent, [rawBackend]() {
                delete rawBackend;
            });
            detached->titleLabel->installEventFilter(&destroyBackendOnTitleHide);
            QVERIFY(!dest->attachSourcePage(std::move(*detached)));
            QVERIFY(destroyBackendOnTitleHide.fired);
            QVERIFY(!dest->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(pageGuard == nullptr);
        }

        // (f1) Backend destroyed AND clearData() re-entered in the same event during
        //      attachSourcePage -> rebuildLayout() (#867 P0): retiring the
        //      just-published entry must not dereference its destroyed backend, the
        //      waiter queued in that event drains through clearData settlement, and
        //      the host remains usable afterwards. The triggering event is the retained
        //      default page's HideToParent in arrangeLayoutPages' hide pass: the
        //      default page survives clearData(), unlike the attached page itself
        //      (deleting an event's receiver inside its own filter is unsafe in Qt).
        {
            std::unique_ptr<MultiSourceImageBackend> src(makePresentedHost());
            std::unique_ptr<MultiSourceImageBackend> dest(makePresentedHost());
            auto detached = src->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            dest->removeSource(QStringLiteral("page.1.1"));
            dest->removeSource(QStringLiteral("page.1.2"));
            QWidget* defaultPage = nullptr;
            for (QWidget* candidate : dest->findChildren<QWidget*>())
            {
                if (candidate->objectName() == QStringLiteral("GraphicsSourcePage")
                    && candidate->property("graphicsSourceId").toString() == QStringLiteral("__default__"))
                {
                    defaultPage = candidate;
                }
            }
            QVERIFY(defaultPage != nullptr);
            QVERIFY(defaultPage->isVisible());
            const QPointer<QWidget> pageGuard(detached->page.data());
            ImageViewBackend* const rawBackend = detached->backend;
            bool waitedCompletion = false;
            LambdaEventFilter destroyAndClear(QEvent::HideToParent, [&dest, rawBackend, &waitedCompletion]() {
                dest->whenPresented([&waitedCompletion]() { waitedCompletion = true; });
                delete rawBackend;
                dest->clearData();
            });
            defaultPage->installEventFilter(&destroyAndClear);
            QVERIFY(!dest->attachSourcePage(std::move(*detached)));
            QVERIFY(destroyAndClear.fired);
            QVERIFY(!dest->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(!dest->hasSourcePage(QStringLiteral("page.1.2")));
            QVERIFY(waitedCompletion);
            QVERIFY(pageGuard == nullptr);
            // The host remains usable: both pages re-register and present cleanly.
            dest->setImage(publishedImage(makeSolidRgba32(32, 32, 44, 55, 66)),
                           QStringLiteral("page.1.1"), QStringLiteral("Recovered A"));
            dest->setImage(publishedImage(makeSolidRgba32(32, 32, 77, 88, 99)),
                           QStringLiteral("page.1.2"), QStringLiteral("Recovered B"));
            QVERIFY(dest->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(dest->hasSourcePage(QStringLiteral("page.1.2")));
            bool presented = false;
            dest->whenPresented([&presented]() { presented = true; });
            QTRY_VERIFY(presented);
            QVERIFY(dest->hasDisplayableImage());
        }

        // (f2) Backend destroyed AND removeSource("page.1.1") re-entered in the same
        //      event (#867 P0): the dead entry retires without a live backend, sibling
        //      page.1.2 survives intact, the waiter queued in that event settles through
        //      the recovery presentation, and page.1.1 can be re-registered under the
        //      same ID. The triggering event is the sibling page's ShowToParent in the
        //      Grid arrange pass (shown before the attached page): the sibling is not
        //      deleted by removeSource("page.1.1"), unlike the attached page itself
        //      (deleting an event's receiver inside its own filter is unsafe in Qt).
        {
            std::unique_ptr<MultiSourceImageBackend> src(makePresentedHost());
            std::unique_ptr<MultiSourceImageBackend> dest(makePresentedHost());
            dest->removeSource(QStringLiteral("page.1.1"));
            dest->setSourceLayout(GraphicsSourceLayout::Grid);
            auto detached = src->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            QWidget* siblingPage = nullptr;
            for (QWidget* candidate : dest->findChildren<QWidget*>())
            {
                if (candidate->objectName() == QStringLiteral("GraphicsSourcePage")
                    && candidate->property("graphicsSourceId").toString() == QStringLiteral("page.1.2"))
                {
                    siblingPage = candidate;
                }
            }
            QVERIFY(siblingPage != nullptr);
            const QPointer<QWidget> pageGuard(detached->page.data());
            ImageViewBackend* const rawBackend = detached->backend;
            bool waitedCompletion = false;
            LambdaEventFilter destroyAndRemove(QEvent::ShowToParent, [&dest, rawBackend, &waitedCompletion]() {
                dest->whenPresented([&waitedCompletion]() { waitedCompletion = true; });
                delete rawBackend;
                dest->removeSource(QStringLiteral("page.1.1"));
            });
            siblingPage->installEventFilter(&destroyAndRemove);
            QVERIFY(!dest->attachSourcePage(std::move(*detached)));
            QVERIFY(destroyAndRemove.fired);
            QVERIFY(!dest->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(dest->hasSourcePage(QStringLiteral("page.1.2")));
            QVERIFY(focusedBackend(*dest, QStringLiteral("page.1.2")) != nullptr);
            QVERIFY(dest->hasDisplayableImage());
            QVERIFY(pageGuard == nullptr);
            // Re-registering page.1.1 succeeds and the queued waiter settles cleanly.
            dest->setImage(publishedImage(makeSolidRgba32(32, 32, 44, 55, 66)),
                           QStringLiteral("page.1.1"), QStringLiteral("Recovered"));
            QVERIFY(dest->hasSourcePage(QStringLiteral("page.1.1")));
            QVERIFY(focusedBackend(*dest, QStringLiteral("page.1.1")) != nullptr);
            QTRY_VERIFY(waitedCompletion);
        }

        // (e) Post-publication replacement during rebuildLayout(): multiSourceAvailabilityChanged
        //     callback removes our entry and installs a replacement page with the same ID page.1.1.
        //     attachSourcePage returns false without removing the replacement page.
        {
            std::unique_ptr<MultiSourceImageBackend> src(makePresentedHost());
            std::unique_ptr<MultiSourceImageBackend> dest(makePresentedHost());
            dest->removeSource(QStringLiteral("page.1.1"));
            auto detached = src->takeSourcePage(QStringLiteral("page.1.1"));
            QVERIFY(detached.has_value());
            detached->backend->setProperty("testTag", QStringLiteral("original"));
            bool replaced = false;
            connect(dest.get(), &MultiSourceImageBackend::multiSourceAvailabilityChanged, dest.get(),
                    [&dest, &replaced](const bool available) {
                        if (replaced || !available || !dest->hasSourcePage(QStringLiteral("page.1.1")))
                            return;
                        replaced = true;
                        dest->removeSource(QStringLiteral("page.1.1"));
                        dest->setImage(publishedImage(makeSolidRgba32(32, 32, 77, 88, 99)),
                                       QStringLiteral("page.1.1"), QStringLiteral("Replacement"));
                    });
            QVERIFY(!dest->attachSourcePage(std::move(*detached)));
            QVERIFY(replaced);
            QVERIFY(dest->hasSourcePage(QStringLiteral("page.1.1")));
            ImageViewBackend* const replacement = focusedBackend(*dest, QStringLiteral("page.1.1"));
            QVERIFY(replacement != nullptr);
            QVERIFY(replacement->property("testTag").isNull());
            dest->setActiveSource(QStringLiteral("page.1.1"));
            bool presented = false;
            dest->whenPresented([&presented] { presented = true; });
            QTRY_VERIFY(presented);
            QVERIFY(dest->hasDisplayableImage());
        }
    }

    void reentrantClearDuringApplyPreservesWaitersAndHostUsability()
    {
        // (g1) #867 P0: a completion drained synchronously inside
        // `applyLatestPayload()` reentrantly clears the host while other sources
        // and waiters are pending. The triggering apply must revalidate instead
        // of writing through its stale entry, every waiter settles exactly once,
        // and the host stays usable.
        MultiSourceImageBackend host;
        host.resize(640, 240);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host, graphics_test::hangLimitMs));
        GraphicsDisplayOptions options;
        options.limitToMonitorRefresh = false;
        host.setDisplayOptions(options);
        host.setSources({{"a", "A"}, {"b", "B"}});

        const auto backendFor = [](MultiSourceImageBackend& h, const QString& pageId) -> ImageViewBackend* {
            for (ImageViewBackend* backend : h.findChildren<ImageViewBackend*>())
            {
                if (backend->property("graphicsSourceId").toString() == pageId)
                {
                    return backend;
                }
            }
            return nullptr;
        };
        const auto makeImage = [](const std::uint32_t sample) {
            return buildNativeImage(
                GraphicsPixelFormat::Mono32, 8, 8, 8 * 4,
                [sample](std::uint8_t* pixels) {
                    for (int pixel = 0; pixel < 64; ++pixel)
                        std::memcpy(pixels + pixel * 4, &sample, 4);
                });
        };

        // The retained default entry carries the busy conversion and the
        // deferred waiters; sibling sources a/b exist so the reentrant clear
        // below must retire and delete their pages mid-apply.
        ImageViewBackend* backendD = backendFor(host, QStringLiteral("__default__"));
        QVERIFY(backendD != nullptr);
        QSemaphore enteredD, releaseD;
        backendD->m_tileScheduler.m_pool.start([&] { enteredD.release(); releaseD.acquire(); });
        const auto unblock = qScopeGuard([&] {
            releaseD.release();
            backendD->m_tileScheduler.m_pool.waitForDone();
        });
        QVERIFY(enteredD.tryAcquire(1, graphics_test::hangLimitMs));
        // Manual zoom forces the tile-conversion path the parked pool blocks.
        backendD->widget()->setFitMode(false);

        host.setImage(publishedImage(makeImage(11)));
        host.setImage(publishedImage(makeImage(22)));
        QVERIFY(backendD->conversionBusy());

        bool clearFired = false;
        int siblingWaiters = 0;
        host.whenPresented([&] {
            clearFired = true;
            // Unpark the worker first: the clear settles against this backend.
            releaseD.release();
            host.clearData();
        });
        host.whenPresented([&] { ++siblingWaiters; });
        // Transfer both waiters onto the default entry's deferred completions.
        host.setImage(publishedImage(makeImage(22)));
        QVERIFY(!clearFired && siblingWaiters == 0);

        // The empty replacement applies through the backend-clear branch; the
        // layout repair it triggers re-applies the retained default entry,
        // whose drained completion runs clearData() synchronously inside the
        // apply, retiring sibling sources a and b mid-flight.
        host.setImage(GraphicsImageHandle{});
        QVERIFY(clearFired);
        QCOMPARE(siblingWaiters, 1);
        QVERIFY(!host.hasSourcePage(QStringLiteral("a")));
        QVERIFY(!host.hasSourcePage(QStringLiteral("b")));
        QVERIFY(host.hasSourcePage(QString()));

        // The host stays usable: b re-registers and presents its fresh payload.
        host.setImage(publishedImage(makeImage(77)), QStringLiteral("b"), QStringLiteral("B"));
        ImageViewBackend* recoveredB = backendFor(host, QStringLiteral("b"));
        QVERIFY(recoveredB != nullptr);
        QTRY_VERIFY(recoveredB->analysisSourceNativeImage());
        QCOMPARE(graphicsImageScalarAt(recoveredB->analysisSourceNativeImage(), 0, 0), 77.0);
    }

    void reentrantReplacementDuringApplyKeepsReplacementDirtyUntilPresented()
    {
        // (g2) #867 P0: a completion drained inside `applyLatestPayload()`
        // overwrites the same surviving (default) entry with a fresh payload.
        // The outer apply must return without clearing the replacement's dirty
        // flag, so the replacement is presented afterwards instead of being lost.
        MultiSourceImageBackend host;
        host.resize(640, 240);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host, graphics_test::hangLimitMs));
        GraphicsDisplayOptions options;
        options.limitToMonitorRefresh = false;
        host.setDisplayOptions(options);

        const auto makeImage = [](const std::uint32_t sample) {
            return buildNativeImage(
                GraphicsPixelFormat::Mono32, 8, 8, 8 * 4,
                [sample](std::uint8_t* pixels) {
                    for (int pixel = 0; pixel < 64; ++pixel)
                        std::memcpy(pixels + pixel * 4, &sample, 4);
                });
        };

        ImageViewBackend* backendD = host.findChild<ImageViewBackend*>();
        QVERIFY(backendD != nullptr);
        QSemaphore enteredD, releaseD;
        backendD->m_tileScheduler.m_pool.start([&] { enteredD.release(); releaseD.acquire(); });
        const auto unblock = qScopeGuard([&] {
            releaseD.release();
            backendD->m_tileScheduler.m_pool.waitForDone();
        });
        QVERIFY(enteredD.tryAcquire(1, graphics_test::hangLimitMs));
        backendD->widget()->setFitMode(false);

        host.setImage(publishedImage(makeImage(11)));
        host.setImage(publishedImage(makeImage(22)));
        QVERIFY(backendD->conversionBusy());

        bool replacementFired = false;
        int siblingWaiters = 0;
        host.whenPresented([&] {
            replacementFired = true;
            // Suspend first so the fresh payload stays dirty (scheduled
            // presentation is deferred) when the outer apply revalidates.
            host.setPresentationSuspended(true);
            host.setImage(publishedImage(makeImage(33)));
        });
        host.whenPresented([&] { ++siblingWaiters; });
        // Transfer both waiters onto the default entry's deferred completions.
        host.setImage(publishedImage(makeImage(22)));
        QVERIFY(!replacementFired && siblingWaiters == 0);

        // The empty replacement applies through the backend-clear branch; its
        // drained completion overwrites this same entry synchronously inside
        // the apply, which must then refuse to clear the new payload's flag.
        host.setImage(GraphicsImageHandle{});
        QVERIFY(replacementFired);
        QCOMPARE(siblingWaiters, 1);
        QVERIFY(!backendD->analysisSourceNativeImage());

        // Resuming presents the replacement payload that survived the apply.
        releaseD.release();
        host.setPresentationSuspended(false);
        QTRY_VERIFY(backendD->analysisSourceNativeImage());
        QCOMPARE(graphicsImageScalarAt(backendD->analysisSourceNativeImage(), 0, 0), 33.0);
    }

    void reentrantCompletionDestructionSettlesRemainingWaiters()
    {
        // (g3) #867 P0: multiple queued waiters settle through
        // `completePendingPresentations()` (and `activeImagePresented`) while an
        // early callback destroys the heap host or clears the sources. Remaining
        // waiters still settle exactly once and no dead host is touched.
        const auto makeImage = [](const std::uint32_t sample) {
            return buildNativeImage(
                GraphicsPixelFormat::Mono32, 8, 8, 8 * 4,
                [sample](std::uint8_t* pixels) {
                    for (int pixel = 0; pixel < 64; ++pixel)
                        std::memcpy(pixels + pixel * 4, &sample, 4);
                });
        };
        const auto backendFor = [](MultiSourceImageBackend& h, const QString& pageId) -> ImageViewBackend* {
            for (ImageViewBackend* backend : h.findChildren<ImageViewBackend*>())
            {
                if (backend->property("graphicsSourceId").toString() == pageId)
                {
                    return backend;
                }
            }
            return nullptr;
        };
        const auto fireTimer = [](MultiSourceImageBackend& h) {
            QTimer* timer = h.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
            QVERIFY(timer != nullptr);
            QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
        };

        // First waiter destroys the heap host from inside the completion loop.
        {
            auto* host = new MultiSourceImageBackend();
            host->resize(640, 240);
            host->show();
            QVERIFY(QTest::qWaitForWindowExposed(host, graphics_test::hangLimitMs));
            const QPointer<MultiSourceImageBackend> hostGuard(host);
            MultiSourceImageBackend* const rawHost = host;
            host->setImage(publishedImage(makeImage(11)), QStringLiteral("a"), QStringLiteral("A"));
            // Empty replacement: dirty, timer-scheduled, applied through the
            // backend-clear branch so each forwarded share settles synchronously.
            host->setImage(GraphicsImageHandle{}, QStringLiteral("a"), QStringLiteral("A"));

            auto siblingWaiters = std::make_shared<int>(0);
            auto lastWaiter = std::make_shared<int>(0);
            host->whenPresented([rawHost] { delete rawHost; });
            host->whenPresented([siblingWaiters] { ++*siblingWaiters; });
            host->whenPresented([lastWaiter] { ++*lastWaiter; });

            fireTimer(*host);
            QVERIFY(hostGuard == nullptr);
            QCOMPARE(*siblingWaiters, 1);
            QCOMPARE(*lastWaiter, 1);
        }

        // `activeImagePresented` listener clears the sources mid-presentation.
        {
            MultiSourceImageBackend host;
            host.resize(640, 240);
            host.show();
            QVERIFY(QTest::qWaitForWindowExposed(&host, graphics_test::hangLimitMs));
            host.setImage(publishedImage(makeImage(11)), QStringLiteral("a"), QStringLiteral("A"));
            ImageViewBackend* backendA = backendFor(host, QStringLiteral("a"));
            QVERIFY(backendA != nullptr);
            QTRY_VERIFY(!backendA->conversionBusy());

            host.setImage(publishedImage(makeImage(22)), QStringLiteral("a"), QStringLiteral("A"));
            int waiters = 0;
            host.whenPresented([&] { ++waiters; });
            host.whenPresented([&] { ++waiters; });
            host.whenPresented([&] { ++waiters; });

            bool cleared = false;
            connect(&host, &MultiSourceImageBackend::activeImagePresented, &host, [&] {
                if (cleared) return;
                cleared = true;
                host.clearData();
            });
            fireTimer(host);
            QVERIFY(cleared);
            QCOMPARE(waiters, 3);
            QVERIFY(!host.hasSourcePage(QStringLiteral("a")));

            // The host stays usable afterwards.
            host.setImage(publishedImage(makeImage(33)), QStringLiteral("a"), QStringLiteral("A"));
            ImageViewBackend* recoveredA = backendFor(host, QStringLiteral("a"));
            QVERIFY(recoveredA != nullptr);
            QTRY_VERIFY(recoveredA->analysisSourceNativeImage());
            QCOMPARE(graphicsImageScalarAt(recoveredA->analysisSourceNativeImage(), 0, 0), 33.0);
        }
    }

    void setSourcesDestructionFromClearCallbackStopsSafely()
    {
        // (h1) #867 P0: setSources() calls clearData(), which drains a queued
        // whenPresented completion synchronously; that callback deletes the
        // heap host. setSources() must stop there instead of calling
        // ensureSource() on the destroyed host.
        const auto makeImage = [](const std::uint32_t sample) {
            return buildNativeImage(
                GraphicsPixelFormat::Mono32, 8, 8, 8 * 4,
                [sample](std::uint8_t* pixels) {
                    for (int pixel = 0; pixel < 64; ++pixel)
                        std::memcpy(pixels + pixel * 4, &sample, 4);
                });
        };
        auto* host = new MultiSourceImageBackend();
        host->resize(640, 240);
        host->show();
        QVERIFY(QTest::qWaitForWindowExposed(host, graphics_test::hangLimitMs));
        const QPointer<MultiSourceImageBackend> hostGuard(host);
        MultiSourceImageBackend* const rawHost = host;
        GraphicsDisplayOptions options;
        options.limitToMonitorRefresh = true;
        host->setDisplayOptions(options);
        host->setImage(publishedImage(makeImage(11)), QStringLiteral("a"), QStringLiteral("A"));
        // Second admission takes the timer-scheduled path, so the waiter below
        // queues in the host presentation completions (no event loop runs
        // before setSources(), so the timer cannot fire first).
        host->setImage(publishedImage(makeImage(22)), QStringLiteral("a"), QStringLiteral("A"));
        auto callbackFired = std::make_shared<bool>(false);
        host->whenPresented([rawHost, callbackFired] {
            *callbackFired = true;
            delete rawHost;
        });

        host->setSources({{"b", "B"}, {"c", "C"}});

        QVERIFY(*callbackFired);
        QVERIFY(hostGuard == nullptr);
    }

    void reentrantWaiterRegisteredDuringActiveImagePresentedWaitsForNextPass()
    {
        // (h2) #867 P1: presentPendingImages() detaches the current pass's
        // waiters at pass entry. An activeImagePresented listener that
        // registers a new Grid source (not yet presented) and calls
        // whenPresented() during pass 1 must not settle against pass 1's
        // backend snapshot; it settles only when its source presents in
        // pass 2.
        const auto makeImage = [](const std::uint32_t sample) {
            return buildNativeImage(
                GraphicsPixelFormat::Mono32, 8, 8, 8 * 4,
                [sample](std::uint8_t* pixels) {
                    for (int pixel = 0; pixel < 64; ++pixel)
                        std::memcpy(pixels + pixel * 4, &sample, 4);
                });
        };
        const auto backendFor = [](MultiSourceImageBackend& h, const QString& pageId) -> ImageViewBackend* {
            for (ImageViewBackend* backend : h.findChildren<ImageViewBackend*>())
            {
                if (backend->property("graphicsSourceId").toString() == pageId)
                {
                    return backend;
                }
            }
            return nullptr;
        };
        const auto fireTimer = [](MultiSourceImageBackend& h) {
            QTimer* timer = h.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
            QVERIFY(timer != nullptr);
            QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
        };

        MultiSourceImageBackend host;
        host.resize(640, 240);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host, graphics_test::hangLimitMs));
        GraphicsDisplayOptions options;
        options.limitToMonitorRefresh = true;
        host.setDisplayOptions(options);
        host.setSourceLayout(GraphicsSourceLayout::Grid);
        host.setImage(publishedImage(makeImage(11)), QStringLiteral("a"), QStringLiteral("A"));
        ImageViewBackend* backendA = backendFor(host, QStringLiteral("a"));
        QVERIFY(backendA != nullptr);
        QTRY_VERIFY(!backendA->conversionBusy());

        // Timer-scheduled replacement: pass 1 presents this revision.
        host.setImage(publishedImage(makeImage(22)), QStringLiteral("a"), QStringLiteral("A"));
        bool waiter1Settled = false;
        bool waiter2Settled = false;
        host.whenPresented([&] { waiter1Settled = true; });

        bool registeredB = false;
        connect(&host, &MultiSourceImageBackend::activeImagePresented, &host, [&] {
            if (registeredB)
            {
                return;
            }
            registeredB = true;
            // Register and admit a new source that has NOT presented yet,
            // then queue a waiter for it, all inside pass 1.
            host.setImage(publishedImage(makeImage(33)), QStringLiteral("b"), QStringLiteral("B"));
            host.whenPresented([&] { waiter2Settled = true; });
        });

        fireTimer(host); // Pass 1.
        QVERIFY(registeredB);
        // The listener restarted the presentation timer for "b"; hold pass 2
        // until the assertions below have run.
        QTimer* timer = host.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
        QVERIFY(timer != nullptr);
        timer->stop();

        QTRY_VERIFY(waiter1Settled);
        QVERIFY(!waiter2Settled);

        ImageViewBackend* backendB = backendFor(host, QStringLiteral("b"));
        QVERIFY(backendB != nullptr);
        QVERIFY(!backendB->analysisSourceNativeImage());

        fireTimer(host); // Pass 2 presents "b".
        QTRY_VERIFY(waiter2Settled);
        QTRY_VERIFY(backendB->analysisSourceNativeImage());
        QCOMPARE(graphicsImageScalarAt(backendB->analysisSourceNativeImage(), 0, 0), 33.0);
    }

    void emptyVisibleBackendsStillDrainsEntryDeferredWaiters()
    {
        // #867 P1: when presentationActive() is true, m_presentationCompletions
        // is empty, and all visible backends have died while an entry still holds
        // deferredCompletions, presentPendingImages() must still route through
        // the empty-backend cancellation path so those deferred waiters settle.
        const auto makeImage = [](const std::uint32_t sample) {
            return buildNativeImage(
                GraphicsPixelFormat::Mono32, 8, 8, 8 * 4,
                [sample](std::uint8_t* pixels) {
                    for (int pixel = 0; pixel < 64; ++pixel)
                        std::memcpy(pixels + pixel * 4, &sample, 4);
                });
        };
        const auto backendFor = [](MultiSourceImageBackend& h, const QString& pageId) -> ImageViewBackend* {
            for (ImageViewBackend* backend : h.findChildren<ImageViewBackend*>())
            {
                if (backend->property("graphicsSourceId").toString() == pageId)
                {
                    return backend;
                }
            }
            return nullptr;
        };
        const auto fireTimer = [](MultiSourceImageBackend& h) {
            QTimer* timer = h.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
            QVERIFY(timer != nullptr);
            QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
        };

        MultiSourceImageBackend host;
        host.resize(640, 240);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host, graphics_test::hangLimitMs));
        GraphicsDisplayOptions options;
        options.limitToMonitorRefresh = false;
        host.setDisplayOptions(options);
        host.setImage(publishedImage(makeImage(11)), QStringLiteral("a"), QStringLiteral("A"));
        ImageViewBackend* backendA = backendFor(host, QStringLiteral("a"));
        QVERIFY(backendA != nullptr);
        QTRY_VERIFY(!backendA->conversionBusy());

        QSemaphore enteredA, releaseA;
        backendA->m_tileScheduler.m_pool.start([&] { enteredA.release(); releaseA.acquire(); });
        bool poolReleased = false;
        const auto releasePool = [&] {
            if (!poolReleased)
            {
                poolReleased = true;
                releaseA.release();
                if (backendA != nullptr) backendA->m_tileScheduler.m_pool.waitForDone();
            }
        };
        const auto unblock = qScopeGuard([&] { releasePool(); });
        QVERIFY(enteredA.tryAcquire(1, graphics_test::hangLimitMs));
        backendA->widget()->setFitMode(false);

        // Start a conversion on backendA, then queue a second frame so entry "a"
        // stays dirty (`hasPendingPresentations() == true`). Only then does
        // `host.whenPresented()` queue into `m_presentationCompletions`, and the
        // next pass transfers that waiter onto entry "a"'s `deferredCompletions`
        // (leaving `m_presentationCompletions` empty).
        host.setImage(publishedImage(makeImage(22)), QStringLiteral("a"), QStringLiteral("A"));
        QVERIFY(backendA->conversionBusy());
        host.setImage(publishedImage(makeImage(23)), QStringLiteral("a"), QStringLiteral("A"));
        bool deferredSettled = false;
        host.whenPresented([&] { deferredSettled = true; });
        host.setImage(publishedImage(makeImage(33)), QStringLiteral("a"), QStringLiteral("A"));
        QVERIFY(!deferredSettled);

        // Switch to timer-paced mode so we trigger the pass directly, finish
        // the parked worker without pumping queued conversionIdle, and delete
        // backendA so visibleBackends is empty on the next pass.
        options.limitToMonitorRefresh = true;
        host.setDisplayOptions(options);
        releasePool();
        delete backendA;
        backendA = nullptr;
        // Waiter must still be pending in entry "a"'s deferredCompletions before
        // fireTimer(host) runs the empty-backend cancellation path.
        QVERIFY(!deferredSettled);

        fireTimer(host);
        QVERIFY(deferredSettled);

        // Part B (#867 P1): visible backends are STILL ALIVE when snapshotted
        // into `visibleBackends`, then destroyed mid-pass inside
        // `activeImagePresented` while `m_presentationCompletions` is empty and
        // a sibling entry holds `deferredCompletions`. The array stays non-empty
        // (null QPointers), so post-callback liveness checking must still choose
        // the empty-backend cancel path and drain the deferred waiter.
        {
            MultiSourceImageBackend gridHost;
            gridHost.resize(640, 240);
            gridHost.show();
            QVERIFY(QTest::qWaitForWindowExposed(&gridHost, graphics_test::hangLimitMs));
            GraphicsDisplayOptions gridOpts;
            gridOpts.limitToMonitorRefresh = false;
            gridHost.setDisplayOptions(gridOpts);
            gridHost.setSourceLayout(GraphicsSourceLayout::Grid);
            gridHost.setImage(publishedImage(makeImage(11)), QStringLiteral("a"), QStringLiteral("A"));
            gridHost.setImage(publishedImage(makeImage(12)), QStringLiteral("b"), QStringLiteral("B"));
            ImageViewBackend* gridA = backendFor(gridHost, QStringLiteral("a"));
            ImageViewBackend* gridB = backendFor(gridHost, QStringLiteral("b"));
            QVERIFY(gridA != nullptr && gridB != nullptr);
            {
                bool initialPresented = false;
                gridHost.whenPresented([&] { initialPresented = true; });
                QTRY_VERIFY(initialPresented);
            }
            QTRY_VERIFY(!gridA->conversionBusy() && !gridB->conversionBusy());

            QSemaphore enteredB, releaseB;
            gridB->m_tileScheduler.m_pool.start([&] { enteredB.release(); releaseB.acquire(); });
            bool releasedB = false;
            const auto finishB = [&] {
                if (!releasedB)
                {
                    releasedB = true;
                    releaseB.release();
                    if (gridB != nullptr) gridB->m_tileScheduler.m_pool.waitForDone();
                }
            };
            const auto guardB = qScopeGuard([&] { finishB(); });
            QVERIFY(enteredB.tryAcquire(1, graphics_test::hangLimitMs));
            gridB->widget()->setFitMode(false);

            // Park "b" as busy, keep entry "b" dirty with a second frame, then
            // move a waiter from m_presentationCompletions onto "b"'s
            // deferredCompletions (leaving m_presentationCompletions empty).
            // Wait for gridA's share of the CompletionGroup to settle first so
            // only "b"'s entry-deferred share remains pending.
            gridHost.setImage(publishedImage(makeImage(22)), QStringLiteral("b"), QStringLiteral("B"));
            QVERIFY(gridB->conversionBusy());
            gridHost.setImage(publishedImage(makeImage(23)), QStringLiteral("b"), QStringLiteral("B"));
            bool midPassDeferredSettled = false;
            gridHost.whenPresented([&] { midPassDeferredSettled = true; });
            gridHost.setImage(publishedImage(makeImage(33)), QStringLiteral("b"), QStringLiteral("B"));
            {
                bool aShareSettled = false;
                gridA->whenPresented([&] { aShareSettled = true; });
                QTRY_VERIFY(aShareSettled);
            }
            QVERIFY(!midPassDeferredSettled);

            // Switch to timer-paced mode and queue a fresh frame on active "a"
            // so the next pass snapshots both live {gridA, gridB} into
            // visibleBackends, presents "a", and emits activeImagePresented.
            gridOpts.limitToMonitorRefresh = true;
            gridHost.setDisplayOptions(gridOpts);
            gridHost.setImage(publishedImage(makeImage(44)), QStringLiteral("a"), QStringLiteral("A"));

            // Grid presents every registered page, including the host's default
            // page, so all of their backends are snapshotted into
            // `visibleBackends`. Destroy every one of them mid-pass so no live
            // visible backend survives the callback.
            QList<QPointer<ImageViewBackend>> passBackends;
            for (ImageViewBackend* backend : gridHost.findChildren<ImageViewBackend*>())
            {
                passBackends.push_back(backend);
            }
            QVERIFY(passBackends.size() >= 2);
            bool destroyedInPass = false;
            bool stillPendingAfterDeletes = false;
            connect(&gridHost, &MultiSourceImageBackend::activeImagePresented, &gridHost, [&] {
                if (destroyedInPass) return;
                destroyedInPass = true;
                finishB();
                gridA = nullptr;
                gridB = nullptr;
                for (const QPointer<ImageViewBackend>& backend : passBackends)
                {
                    delete backend.data();
                }
                stillPendingAfterDeletes = !midPassDeferredSettled;
            });

            fireTimer(gridHost);
            QVERIFY(destroyedInPass);
            QVERIFY(stillPendingAfterDeletes);
            QVERIFY(midPassDeferredSettled);
        }
    }

    void presentPendingImagesNoWaiterWarmPathAllocatesNothing()
    {
        // #867 P1/P2: verify C++ `operator new` counts intercepted on the
        // measuring (GUI) thread (does not measure direct malloc(); Qt-internal
        // allocations are counted only where Qt resolves to this replacement
        // `operator new`, e.g. macOS flat lookup, not Windows Qt DLLs; other
        // threads' concurrent allocations are reported separately):
        //   (1) Positive control confirms the counter intercepts allocations
        //       (both local and, on flat-namespace platforms, inside the library).
        //   (2) 8 idle warm no-waiter `presentPendingImages()` timer fires
        //       perform 0 `operator new` calls (no deque/snapshot heap allocs).
        //   (3) 8 continuous fresh pre-built frames applied through
        //       `setImage()` + `presentPendingImages()` with no waiters verify
        //       each frame actually reaches the backend and stays within the
        //       bounded per-frame conversion count (no extra pass-queue growth).
        const auto makeImage = [](const std::uint32_t sample) {
            return buildNativeImage(
                GraphicsPixelFormat::Mono32, 8, 8, 8 * 4,
                [sample](std::uint8_t* pixels) {
                    for (int pixel = 0; pixel < 64; ++pixel)
                        std::memcpy(pixels + pixel * 4, &sample, 4);
                });
        };
        const auto fireTimer = [](MultiSourceImageBackend& h) {
            QTimer* timer = h.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
            QVERIFY(timer != nullptr);
            QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
        };

        // (1) Instrumentation positive control.
        std::size_t positiveControlAllocs = 0;
        {
            ScopedPresentAllocationCounter counter;
            auto probe = std::make_unique<std::uint64_t>(0x12345678ULL);
            Q_UNUSED(probe);
            positiveControlAllocs = counter.count();
        }
        QVERIFY(positiveControlAllocs >= 1U);

        MultiSourceImageBackend host;
        host.resize(640, 240);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host, graphics_test::hangLimitMs));
        GraphicsDisplayOptions options;
        options.limitToMonitorRefresh = true;
        host.setDisplayOptions(options);

        const QString sourceId = QStringLiteral("a");
        const QString sourceTitle = QStringLiteral("A");
        host.setImage(publishedImage(makeImage(11)), sourceId, sourceTitle);
        bool presented = false;
        host.whenPresented([&] { presented = true; });
        QTRY_VERIFY(presented);

        ImageViewBackend* backendA = nullptr;
        for (ImageViewBackend* candidate : host.findChildren<ImageViewBackend*>())
        {
            if (candidate->property("graphicsSourceId").toString() == sourceId)
            {
                backendA = candidate;
                break;
            }
        }
        QVERIFY(backendA != nullptr);
        QTRY_VERIFY(!backendA->conversionBusy());
        QCoreApplication::processEvents();

        QTimer* presentationTimer = host.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
        QVERIFY(presentationTimer != nullptr);

        // Warm one full pass outside the measured window so any lazy
        // presentation state is established before counting.
        fireTimer(host);

        // (2) Idle warm no-waiter passes: 0 C++ `operator new` calls across 8 fires.
        std::size_t idleAllocations = 0;
        {
            ScopedPresentAllocationCounter counter;
            // No QVERIFY inside the measured window: QtTest's own logging
            // may allocate. Record the invocation outcomes instead.
            bool invoked[8] = {};
            for (int pass = 0; pass < 8; ++pass)
            {
                invoked[pass] = QMetaObject::invokeMethod(
                    presentationTimer, "timeout", Qt::DirectConnection);
            }
            idleAllocations = counter.count();
            for (const bool ok : invoked) QVERIFY(ok);
        }
        qInfo() << "presentPendingImages warm no-waiter idle passes: operator_new=" << idleAllocations
                << "positive_control=" << positiveControlAllocs;
        QCOMPARE(idleAllocations, std::size_t(0));

        // (3) Continuous warm frame admission + presentation with no waiters,
        // compared against the same-build direct `ImageViewBackend::setImage()`
        // baseline: pre-build 8 distinct frames outside the measured window,
        // measure direct backend `setImage()` first, then measure the full
        // `MultiSourceImageBackend::setImage()` + timer pass path, verifying
        // every frame reached `backendA` and `MultiSourceImageBackend` adds
        // zero extra `operator new` calls over direct `ImageViewBackend::setImage()`.
        std::array<ImageSamples, 8> directFrames;
        std::array<ImageSamples, 8> multiFrames;
        for (std::size_t i = 0; i < directFrames.size(); ++i)
        {
            directFrames[i] = makeImage(static_cast<std::uint32_t>(20U + i));
            multiFrames[i] = makeImage(static_cast<std::uint32_t>(40U + i));
        }

        // Same-build direct ImageViewBackend::setImage() baseline (warmed first).
        backendA->setImage(publishedImage(makeImage(18)));
        QTRY_VERIFY(!backendA->conversionBusy());
        QCoreApplication::processEvents();
        std::size_t directMaxAllocs = 0;
        std::size_t directMinAllocs = std::numeric_limits<std::size_t>::max();
        std::size_t directOtherThreadAllocs = 0;
        for (std::size_t i = 0; i < directFrames.size(); ++i)
        {
            std::size_t count = 0;
            {
                ScopedPresentAllocationCounter counter;
                backendA->setImage(publishedImage(directFrames[i]));
                count = counter.count();
                directOtherThreadAllocs += counter.otherThreadCount();
            }
            directMinAllocs = std::min(directMinAllocs, count);
            directMaxAllocs = std::max(directMaxAllocs, count);
            QTRY_VERIFY(!backendA->conversionBusy());
            QTRY_VERIFY(backendA->analysisSourceNativeImage());
            QCOMPARE(graphicsImageScalarAt(backendA->analysisSourceNativeImage(), 0, 0),
                     static_cast<double>(20U + i));
            QCoreApplication::processEvents();
        }

        // Warm one MultiSourceImageBackend continuous replacement pass before measuring.
        host.setImage(publishedImage(makeImage(39)), sourceId, sourceTitle);
        fireTimer(host);
        QTRY_VERIFY(!backendA->conversionBusy());
        QCoreApplication::processEvents();

        std::size_t multiMaxAllocs = 0;
        std::size_t multiMinAllocs = std::numeric_limits<std::size_t>::max();
        std::size_t multiOtherThreadAllocs = 0;
        for (std::size_t i = 0; i < multiFrames.size(); ++i)
        {
            bool ok = false;
            std::size_t count = 0;
            {
                ScopedPresentAllocationCounter counter;
                host.setImage(publishedImage(multiFrames[i]), sourceId, sourceTitle);
                ok = QMetaObject::invokeMethod(
                    presentationTimer, "timeout", Qt::DirectConnection);
                count = counter.count();
                multiOtherThreadAllocs += counter.otherThreadCount();
            }
            QVERIFY(ok);
            multiMinAllocs = std::min(multiMinAllocs, count);
            multiMaxAllocs = std::max(multiMaxAllocs, count);
            QTRY_VERIFY(!backendA->conversionBusy());
            QTRY_VERIFY(backendA->analysisSourceNativeImage());
            QCOMPARE(graphicsImageScalarAt(backendA->analysisSourceNativeImage(), 0, 0),
                     static_cast<double>(40U + i));
            QCoreApplication::processEvents();
        }
        qInfo() << "presentPendingImages continuous 8-frame no-waiter operator_new:"
                << "direct_min=" << directMinAllocs << "direct_max=" << directMaxAllocs
                << "multi_min=" << multiMinAllocs << "multi_max=" << multiMaxAllocs
                << "other_thread_direct=" << directOtherThreadAllocs
                << "other_thread_multi=" << multiOtherThreadAllocs;
        // MultiSourceImageBackend::setImage() + presentPendingImages() must add
        // zero extra C++ `operator new` calls over direct ImageViewBackend::setImage().
        QVERIFY(multiMaxAllocs <= directMaxAllocs);
    }

    void regionIdsStayUniqueAfterClearRois()
    {
        // Results outlive their ROI, so a reused id would bind a new ROI to
        // an old region's retained result tabs.
        QGraphicsScene scene;
        QGraphicsView view(&scene);
        QWidget menuParent;
        LineProfileOverlayController controller(&scene, &view, &menuParent);
        controller.setImageSize(QSize(20, 20));

        std::optional<AnalysisRequest> request;
        controller.setAnalysisRequestCallback([&request](AnalysisRequest value)
        {
            request = std::move(value);
        });

        const auto createLineAndRequestId = [&]() -> std::uint64_t
        {
            request.reset();
            if (!selectContextAction(controller, view, QStringLiteral("Line")))
            {
                return 0;
            }
            controller.handleSceneClick(QPointF(2.2, 2.2), Qt::LeftButton);
            controller.handleSceneClick(QPointF(12.2, 2.2), Qt::LeftButton);
            controller.handleSceneDoubleClick(QPointF(7.5, 2.5), Qt::LeftButton);
            return request.has_value() ? request->region.id : 0;
        };

        const std::uint64_t first = createLineAndRequestId();
        QVERIFY(first != 0);
        QVERIFY(selectContextAction(controller, view, QStringLiteral("Clear ROIs")));
        const std::uint64_t second = createLineAndRequestId();
        QVERIFY(second != 0);
        QVERIFY2(second != first, "A region created after Clear ROIs reused a previous id.");
    }
};

QTEST_MAIN(ImageViewBackendRoiTests)

#include "ImageViewBackendRoiTests.moc"
