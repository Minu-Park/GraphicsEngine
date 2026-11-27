#pragma once

/**
 * @file GraphicsSharedAllocation.h
 * @brief Mapping-backed GraphicsAllocation living in a LocalIpc SharedRegion.
 *
 * Each allocation places a lock-free release/acquire generation word at the start
 * of its SharedRegion before the aligned sample payload. Publication seals the
 * active generation with memory_order_release without per-frame mprotect or
 * VirtualProtect calls; readers open OS-enforced read-only views (PROT_READ /
 * FILE_MAP_READ) and validate the expected generation with memory_order_acquire.
 */

#include "GraphicsEngineBackendExport.h"
#include "engine/GraphicsAllocation.h"
#include "engine/GraphicsSpan.h"
#include "ipc/RegionDescriptor.h"
#include "ipc/SharedRegion.h"

#include <QString>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <thread>

namespace graphics_backend_detail {
class ManagedArena;
}

class GRAPHICSENGINEBACKEND_EXPORT GraphicsSharedAllocation final : public GraphicsAllocation
{
public:
    static constexpr std::size_t kHeaderAlignment = 64U;

    struct SharedHeader
    {
        std::atomic<std::uint32_t> generation{0U};
    };
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

    [[nodiscard]] static bool canAllocateSize(std::size_t bytes, std::size_t alignment) noexcept;

    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> createWritable(
        std::size_t bytes,
        std::size_t alignment = alignof(std::max_align_t),
        std::uint32_t generation = 1U,
        std::uint64_t domainId = 0U) noexcept;

    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> openReadOnly(
        Ipc::RegionDescriptor descriptor,
        std::size_t mappedBytes,
        std::size_t payloadOffset,
        std::size_t payloadCapacity,
        std::size_t alignment,
        std::uint32_t expectedGeneration) noexcept;

    [[nodiscard]] static GraphicsResult<GraphicsAllocationRef> createReadOnlyView(
        const GraphicsAllocationRef& source) noexcept;

    [[nodiscard]] static GraphicsResult<GraphicsSpan<std::uint8_t>> importReadOnlyBytes(
        const GraphicsAllocationRef& allocation,
        std::size_t byteOffset = 0U,
        std::size_t bytes = (std::numeric_limits<std::size_t>::max)(),
        std::size_t alignment = 1U) noexcept;

    [[nodiscard]] bool isReadOnlyView() const noexcept { return m_readOnlyView; }
    [[nodiscard]] std::size_t payloadOffset() const noexcept { return m_payloadOffset; }
    [[nodiscard]] std::size_t payloadAlignment() const noexcept { return m_alignment; }
    [[nodiscard]] std::size_t mappedBytes() const noexcept;
    [[nodiscard]] std::uint32_t loadPublishedGeneration() const noexcept;

    [[nodiscard]] const Ipc::RegionDescriptor& readOnlyDescriptor() const noexcept;
    [[nodiscard]] Ipc::RegionDescriptor exportReadOnlyDescriptor(QString* error = nullptr) const;
    [[nodiscard]] const std::shared_ptr<Ipc::SharedRegion>& sharedRegion() const noexcept { return m_region; }

private:
    friend class graphics_backend_detail::ManagedArena;

    [[nodiscard]] static GraphicsSharedAllocation* createForArena(
        std::weak_ptr<graphics_backend_detail::ManagedArena> arena,
        std::uint64_t domainId,
        std::uint64_t producerId,
        std::size_t bytes,
        std::size_t alignment,
        std::uint32_t generation,
        std::thread::id reserveThread) noexcept;

    GraphicsSharedAllocation(
        std::weak_ptr<graphics_backend_detail::ManagedArena> arena,
        std::uint64_t domainId,
        std::uint64_t producerId,
        std::shared_ptr<Ipc::SharedRegion> region,
        std::byte* payloadBase,
        std::size_t payloadCapacity,
        std::size_t payloadOffset,
        std::size_t alignment,
        std::uint32_t generation,
        GraphicsAllocationOrigin origin,
        GraphicsAllocationState state,
        std::thread::id reserveThread,
        GraphicsAllocationRef retainedSource,
        bool readOnlyView) noexcept;

    [[nodiscard]] std::uint64_t producerId() const noexcept { return m_producerId; }
    [[nodiscard]] std::thread::id reserveThread() const noexcept { return m_reserveThread; }
    void regrant(std::thread::id reserveThread) noexcept;
    void destroySelf() noexcept { delete this; }

    void onPublish() noexcept override;
    void destroy() noexcept override;

    [[nodiscard]] SharedHeader* mutableHeader() noexcept;
    [[nodiscard]] const SharedHeader* constHeader() const noexcept;

    std::weak_ptr<graphics_backend_detail::ManagedArena> m_arena;
    std::uint64_t m_producerId = 0;
    std::size_t m_payloadOffset = 0;
    std::size_t m_alignment = 0;
    std::thread::id m_reserveThread{};
    // Destroy m_region before m_retainedSource so a reader unmaps before the source can regrant.
    GraphicsAllocationRef m_retainedSource;
    std::shared_ptr<Ipc::SharedRegion> m_region;
    bool m_readOnlyView = false;
    GraphicsSharedAllocation* m_prev = nullptr;
    GraphicsSharedAllocation* m_next = nullptr;
    bool m_inWritableList = false;
};
