#include "engine/io/GraphicsFixedFrameDetach.h"

#include "backend/GraphicsSharedAllocation.h"
#include "engine/GraphicsFrameInternals.h"
#include "engine/io/GraphicsSaveSnapshot.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

namespace
{

[[nodiscard]] bool isFixedBufferAllocation(const graphics_frame_detail::GraphicsAllocation* const alloc) noexcept
{
    const auto* const shared = dynamic_cast<const GraphicsSharedAllocation*>(alloc);
    return shared != nullptr && shared->isFixedBufferSet();
}

struct FixedSpanProbe final
{
    bool hasFixed = false;
    std::size_t totalBytes = 0;
    std::size_t alignment = 1;
    bool valid = true;

    template <typename T>
    void operator()(const GraphicsSpan<T>& span, const std::size_t spanAlignment, std::size_t) noexcept
    {
        if (span.empty() || !valid) return;
        if (!isFixedBufferAllocation(span.allocation().get())) return;
        hasFixed = true;
        valid = graphics_frame_detail::appendGraphicsAligned(totalBytes, span.sizeBytes(), spanAlignment);
        alignment = (std::max)(alignment, spanAlignment);
    }
};

struct FixedSpanDetacher final
{
    const GraphicsSpan<std::uint8_t>& block;
    std::uint8_t* memory = nullptr;
    std::size_t totalBytes = 0;
    bool valid = true;

    template <typename T>
    void operator()(GraphicsSpan<T>& span, const std::size_t spanAlignment, std::size_t) noexcept
    {
        if (span.empty() || !valid) return;
        if (!isFixedBufferAllocation(span.allocation().get())) return;
        const std::size_t bytes = span.sizeBytes();
        valid = graphics_frame_detail::appendGraphicsAligned(totalBytes, bytes, spanAlignment);
        if (!valid) return;
        const std::size_t offset = totalBytes - bytes;
        std::memcpy(memory + offset, span.data(), bytes);
        auto moved = GraphicsFrameAssembler::slice<T>(block, offset, span.size());
        valid = moved.hasValue();
        if (valid) span = std::move(moved).value();
    }
};

template <typename Payload, typename AddFn, typename ExtractFn>
void detachFixedPayload(std::shared_ptr<const Payload>& holder, AddFn&& addToAssembler, ExtractFn&& extractFromFrame)
{
    if (!holder) return;
    GraphicsFrameAssembler probeAsm(GraphicsFrameContext::local());
    addToAssembler(probeAsm, *holder);
    FixedSpanProbe probe;
    graphics_frame_detail::forEachSpan(probeAsm.content(), probe);
    if (!probe.hasFixed || !probe.valid || probe.totalBytes == 0U) return;

    auto reserved = probeAsm.reserve<std::uint8_t>(probe.totalBytes, probe.alignment);
    if (!reserved) return;
    std::uint8_t* const samples = reserved.value().data();
    const GraphicsSpan<std::uint8_t> block = probeAsm.seal(std::move(reserved).value());
    FixedSpanDetacher detacher{block, samples};
    graphics_frame_detail::forEachSpanMutable(probeAsm.content(), detacher);
    if (!detacher.valid) return;
    auto published = std::move(probeAsm).publish();
    if (!published) return;
    holder = std::make_shared<const Payload>(extractFromFrame(published.value()));
}

void detachFixedImage(GraphicsImage& image)
{
    if (image.pixels.empty() || !isFixedBufferAllocation(image.pixels.allocation().get())) return;
    GraphicsFrameAssembler assembler(GraphicsFrameContext::local());
    auto reserved = assembler.reserve<std::uint8_t>(image.pixels.sizeBytes(), 64U);
    if (!reserved) return;
    std::memcpy(reserved.value().data(), image.pixels.data(), image.pixels.sizeBytes());
    GraphicsImage copy = image;
    copy.pixels = assembler.seal(std::move(reserved).value());
    assembler.addImage("image", std::move(copy));
    auto published = std::move(assembler).publish();
    if (!published || published.value().images().empty()) return;
    image = published.value().images().front().payload;
}

} // namespace

std::shared_ptr<const GraphicsFrame> detachFixedBufferFrame(const std::shared_ptr<const GraphicsFrame>& frame)
{
    if (!frame || !frame->isValid()) return frame;
    FixedSpanProbe probe;
    graphics_frame_detail::forEachSpan(*frame, probe);
    if (!probe.hasFixed) return frame;
    if (!probe.valid || probe.totalBytes == 0U) return {};
    GraphicsFrameAssembler assembler(GraphicsFrameContext::local());
    auto reserved = assembler.reserve<std::uint8_t>(probe.totalBytes, probe.alignment);
    if (!reserved) return {};
    std::uint8_t* const samples = reserved.value().data();
    const GraphicsSpan<std::uint8_t> block = assembler.seal(std::move(reserved).value());
    assembler.revise(*frame);
    FixedSpanDetacher detacher{block, samples};
    graphics_frame_detail::forEachSpanMutable(assembler.content(), detacher);
    if (!detacher.valid) return {};
    auto detached = std::move(assembler).publish();
    if (!detached) return {};
    return std::make_shared<const GraphicsFrame>(std::move(detached).value());
}

void detachFixedBufferSaveSnapshot(GraphicsSaveSnapshot& snapshot)
{
    if (snapshot.frame)
    {
        if (auto detached = detachFixedBufferFrame(snapshot.frame)) snapshot.frame = std::move(detached);
    }
    for (auto& source : snapshot.scene.sources)
    {
        if (source.root)
        {
            if (auto detached = detachFixedBufferFrame(source.root)) source.root = std::move(detached);
        }
    }
    detachFixedPayload(
        snapshot.selected.range,
        [](GraphicsFrameAssembler& a, const RangeFrame& r) { a.addRange("range", r); },
        [](const GraphicsFrame& f) { return f.ranges().front().payload; });
    detachFixedPayload(
        snapshot.selected.pointCloud,
        [](GraphicsFrameAssembler& a, const PointCloudData& p) { a.addPointCloud("cloud", p); },
        [](const GraphicsFrame& f) { return f.pointClouds().front().payload; });
    detachFixedPayload(
        snapshot.selected.surface,
        [](GraphicsFrameAssembler& a, const SurfaceMeshData& s) { a.addSurface("surface", s); },
        [](const GraphicsFrame& f) { return f.surfaces().front().payload; });
    if (snapshot.image.nativeImage) detachFixedImage(*snapshot.image.nativeImage);
    detachFixedPayload(
        snapshot.image.rangeFrame,
        [](GraphicsFrameAssembler& a, const RangeFrame& r) { a.addRange("range", r); },
        [](const GraphicsFrame& f) { return f.ranges().front().payload; });
}
