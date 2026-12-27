#pragma once

#include <GraphicsEngine/GraphicsFrame.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

namespace graphics_test
{
using namespace graphics_frame_detail;

// Stand-in for an already supplied fixed frame buffer. No vendor/device calls.
class FixedSource final : public GraphicsFrameContextSource
{
public:
    explicit FixedSource(std::size_t capacity)
        : m_capacity(capacity)
        , m_storage(capacity, std::uint8_t{0xABU})
        , m_allocator(std::make_shared<FixedAllocator>(m_storage.data(), capacity, m_returns))
    {
    }
    std::uint8_t* data() noexcept { return m_storage.data(); }
    std::size_t size() const noexcept { return m_capacity; }
    std::size_t returns() const noexcept { return *m_returns; }
    std::size_t fallbackRequests = 0U;
    void fill(const std::uint8_t pattern) noexcept { std::memset(m_storage.data(), pattern, m_capacity); }

private:
    class FixedAllocation final : public GraphicsAllocation
    {
    public:
        FixedAllocation(std::byte* const memory, const std::size_t bytes,
                        std::shared_ptr<std::size_t> returns) noexcept
            : GraphicsAllocation(memory, bytes, GraphicsAllocationOrigin::Managed, 0U, GraphicsAllocationState::Writable)
            , m_returns(std::move(returns))
        {
        }
        void destroy() noexcept override { ++*m_returns; delete this; }
        std::shared_ptr<std::size_t> m_returns;
    };
    class FixedAllocator final : public GraphicsFrameAllocator
    {
    public:
        FixedAllocator(std::uint8_t* const base, const std::size_t capacity,
                       std::shared_ptr<std::size_t> returns) noexcept
            : m_base(base)
            , m_capacity(capacity)
            , m_returns(std::move(returns))
        {
        }
        GraphicsResult<GraphicsAllocationSlice> allocate(const std::size_t bytes, std::size_t) noexcept override
        {
            if (bytes > m_capacity) return GraphicsFrameError::Capacity;
            auto* alloc = new FixedAllocation(reinterpret_cast<std::byte*>(m_base), m_capacity, m_returns);
            return GraphicsAllocationSlice{GraphicsAllocationRef::adoptNew(alloc), 0U, bytes};
        }
        std::uint8_t* m_base = nullptr;
        std::size_t m_capacity = 0;
        std::shared_ptr<std::size_t> m_returns;
    };

    GraphicsResult<GraphicsFrameContext> beginFrame(const std::size_t bytes) noexcept override
    {
        if (bytes > m_capacity) return GraphicsFrameError::Capacity;
        return GraphicsFrameContext(m_allocator, m_pool);
    }
    GraphicsResult<GraphicsFrameContext> beginFallbackFrame(std::size_t) noexcept override
    {
        ++fallbackRequests;
        return GraphicsFrameContext::local().withContentPool(m_pool);
    }
    std::shared_ptr<GraphicsFrameContentPool> contentPool() const noexcept override { return m_pool; }
    std::size_t fixedBufferBytes() const noexcept override { return m_capacity; }

    std::size_t m_capacity = 0;
    std::vector<std::uint8_t> m_storage;
    std::shared_ptr<std::size_t> m_returns = std::make_shared<std::size_t>(0U);
    std::shared_ptr<FixedAllocator> m_allocator;
    std::shared_ptr<GraphicsFrameContentPool> m_pool = GraphicsFrameContentPool::create(4U);
};

/** Ordinary complete image plus a caller-declared original sharing its fixed bytes.
 * The typed view's interpretation is explicit producer provenance, not a claim of
 * an exact standardized GE alias. A second complete image is independent. */
struct SharedOriginalImageFixture
{
    static constexpr int width = 6, height = 4, rowBytes = width * 2;
    int stride;
    int originalRows;
    std::vector<std::uint8_t> bytes;
    GraphicsSampleComponentLayout layout;

    SharedOriginalImageFixture(int padding, bool opaque, int claimedRows = height)
        : stride(rowBytes + padding), originalRows(claimedRows), bytes(stride * height)
    {
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < stride; ++x)
                bytes[y * stride + x] = static_cast<std::uint8_t>(x < rowBytes
                    ? 32 + y * 11 + x * 4 : 0x80 + y * 8 + x - rowBytes);
        layout.parts.resize(1U);
        if (!opaque)
        {
            layout.format = GraphicsFormatRegistry::find(GraphicsFormatAuthority::Pfnc, 0x02100032U)->identity(); // YUV422_8
            layout.extent = GraphicsSampleExtent{width, static_cast<std::uint64_t>(originalRows)};
            auto& part = layout.parts.front();
            part.kind = GraphicsSampleStorageKind::Raster;
            part.extent = layout.extent;
            part.raster = GraphicsRasterLayout{GraphicsSampleRowBoundary::LinePadded, static_cast<std::uint64_t>(stride) * 8U};
            part.source.reportedWidth = width;
            part.source.reportedHeight = originalRows;
            part.source.reportedXPadding = padding;
            part.byteOrder = GraphicsSampleByteOrder::NotApplicable;
        }
    }

    [[nodiscard]] std::size_t originalBytes() const { return static_cast<std::size_t>(stride * originalRows); }
    [[nodiscard]] GraphicsResult<GraphicsFrame> publish(FixedSource& slot, bool originalFirst,
                                                        bool independent = true) const
    {
        std::memcpy(slot.data(), bytes.data(), bytes.size());
        if (independent) std::memcpy(slot.data() + bytes.size(), bytes.data(), bytes.size());
        GraphicsFrameBuilder builder(slot);
        const auto original = [&] {
            builder.addSourceComponent("original", layout, {{slot.data(), originalBytes()}});
        };
        if (originalFirst) original();
        builder.addImage("display", {slot.data(), width, height, GraphicsImagePixelFormat::YCbCr422_8, stride, bytes.size()})
            .descriptor().derivedFromSources.push_back({"original", 0U});
        if (!originalFirst) original();
        if (independent)
            builder.addImage("independent", {slot.data() + bytes.size(), width, height,
                GraphicsImagePixelFormat::YCbCr422_8, stride, bytes.size()});
        return builder.publish();
    }
};
} // namespace graphics_test
