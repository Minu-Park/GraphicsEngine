#pragma once

/**
 * @file GraphicsFramePlaneOutbox.h
 * @brief Internal zero-allocation intrusive FIFO outbox for duplex frame-plane sessions.
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace GraphicsFramePlane {

enum class OutboundState : std::uint8_t
{
    Idle = 0,
    Linked = 1,
    Started = 2
};

enum class OutboundKind : std::uint8_t
{
    HostInstall = 1,
    HostGrant = 2,
    HostFrame = 3,
    HostRetire = 4,
    PeerCreditRequest = 5,
    PeerPublish = 6,
    PeerRelease = 7,
    PeerGoodbye = 8,
    HostReclaim = 9,
    HostClassUpdate = 10,
    HostClassRefused = 11,
    PeerClassDemand = 12,
    PeerTransaction = 13,
    HostClassDemandResult = 14,
    PeerCreateBufferSet = 15,
    HostBufferSetCreated = 16,
    HostBufferSetGrant = 17,
    PeerReleaseBufferSet = 18,
    HostClassRetire = 19,
    PeerClassRetired = 20
};

class Outbox;

/** Fixed intrusive outbox node embedded on stable session/backing/lease records. */
struct OutboundLink final
{
    OutboundLink* prev = nullptr;
    OutboundLink* next = nullptr;
    OutboundLink* batchNext = nullptr;
    Outbox* owner = nullptr;
    void* record = nullptr;
    OutboundKind kind = OutboundKind::HostInstall;
    OutboundState state = OutboundState::Idle;

    OutboundLink() noexcept = default;
    OutboundLink(const OutboundLink&) = delete;
    OutboundLink& operator=(const OutboundLink&) = delete;
    OutboundLink(OutboundLink&&) = delete;
    OutboundLink& operator=(OutboundLink&&) = delete;

    void bind(Outbox* const ownerIn, void* const recordIn, const OutboundKind kindIn) noexcept
    {
        owner = ownerIn;
        record = recordIn;
        kind = kindIn;
    }

    [[nodiscard]] bool isIdle() const noexcept
    {
        return state == OutboundState::Idle;
    }
};

/** Stack-built singly-linked batch of prepared links for atomic validation and enqueue. */
struct OutboundBatch final
{
    OutboundLink* head = nullptr;
    OutboundLink* tail = nullptr;
    std::size_t count = 0;
    bool invalid = false;

    OutboundBatch() noexcept = default;
    OutboundBatch(const OutboundBatch&) = delete;
    OutboundBatch& operator=(const OutboundBatch&) = delete;
    OutboundBatch(OutboundBatch&&) = delete;
    OutboundBatch& operator=(OutboundBatch&&) = delete;

    ~OutboundBatch() noexcept
    {
        clearUncommitted();
    }

    void push(OutboundLink& link) noexcept
    {
        if (invalid || &link == tail || link.batchNext != nullptr) {
            invalid = true;
            return;
        }
        link.batchNext = nullptr;
        if (!head) {
            head = &link;
            tail = &link;
        } else {
            tail->batchNext = &link;
            tail = &link;
        }
        ++count;
    }

    void clearUncommitted() noexcept
    {
        OutboundLink* cur = head;
        while (cur != nullptr) {
            OutboundLink* const nxt = cur->batchNext;
            cur->batchNext = nullptr;
            cur = nxt;
        }
        head = nullptr;
        tail = nullptr;
        count = 0;
        invalid = false;
    }

    [[nodiscard]] bool empty() const noexcept
    {
        return head == nullptr && !invalid;
    }
};

/** Intrusive per-session FIFO outbox with short-lock batch admission and single-drainer completion. */
class Outbox final
{
public:
    enum class CommitStatus : std::uint8_t
    {
        Committed = 0,
        Closed = 1,
        StateViolation = 2
    };

    struct Hooks final
    {
        void (*wake)(void* ctx) noexcept = nullptr;
        void* ctx = nullptr;
    };

    Outbox() noexcept = default;
    Outbox(const Outbox&) = delete;
    Outbox& operator=(const Outbox&) = delete;

    void setHooks(const Hooks hooks) noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_hooks = hooks;
    }

    [[nodiscard]] std::mutex& mutex() const noexcept
    {
        return m_mutex;
    }

    [[nodiscard]] CommitStatus commit(OutboundBatch& batch) noexcept
    {
        bool shouldWake = false;
        CommitStatus status = CommitStatus::Committed;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            status = commitLocked(batch, &shouldWake);
        }
        wakeOutsideLock(shouldWake);
        return status;
    }

    [[nodiscard]] CommitStatus commitSingle(OutboundLink& link) noexcept
    {
        OutboundBatch batch;
        batch.push(link);
        return commit(batch);
    }

    [[nodiscard]] CommitStatus commitLocked(OutboundBatch& batch, bool* const outShouldWake) noexcept
    {
        *outShouldWake = false;
        if (batch.empty()) {
            return CommitStatus::Committed;
        }

        bool violation = batch.invalid;
        bool blocked = false;
        for (OutboundLink* cur = batch.head; cur != nullptr; cur = cur->batchNext) {
            if (cur->owner != this || cur->state != OutboundState::Idle) {
                violation = true;
            }
            if (isBlockedLocked(cur->kind)) {
                blocked = true;
            }
        }

        if (violation) {
            batch.clearUncommitted();
            if (!m_stateViolation) {
                m_stateViolation = true;
                m_closed = true;
                m_publishRequestClosed = true;
                m_releaseClosed = true;
                *outShouldWake = true;
            }
            return CommitStatus::StateViolation;
        }

        if (blocked) {
            batch.clearUncommitted();
            return CommitStatus::Closed;
        }

        OutboundLink* cur = batch.head;
        while (cur != nullptr) {
            OutboundLink* const nxt = cur->batchNext;
            cur->batchNext = nullptr;
            cur->state = OutboundState::Linked;
            cur->prev = m_tail;
            cur->next = nullptr;
            if (m_tail) {
                m_tail->next = cur;
            } else {
                m_head = cur;
            }
            m_tail = cur;
            ++m_linkedCount;
            cur = nxt;
        }
        const std::size_t totalOwned = m_linkedCount + (m_started ? 1U : 0U);
        if (totalOwned > m_ownedPeak) {
            m_ownedPeak = totalOwned;
        }
        batch.head = nullptr;
        batch.tail = nullptr;
        batch.count = 0;
        batch.invalid = false;
        *outShouldWake = true;
        return CommitStatus::Committed;
    }

    void wakeOutsideLock(const bool shouldWake) const noexcept
    {
        if (shouldWake && m_hooks.wake) {
            m_hooks.wake(m_hooks.ctx);
        }
    }

    void closePublishAndRequestAdmissionLocked() noexcept
    {
        m_publishRequestClosed = true;
    }

    [[nodiscard]] CommitStatus commitGoodbyeAndCloseReleaseAdmission(OutboundLink& goodbyeLink) noexcept
    {
        OutboundBatch batch;
        batch.push(goodbyeLink);
        bool shouldWake = false;
        CommitStatus status = CommitStatus::Closed;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            status = commitLocked(batch, &shouldWake);
            m_releaseClosed = true;
            m_publishRequestClosed = true;
        }
        wakeOutsideLock(shouldWake);
        return status;
    }

    void closeAllAdmissionLocked() noexcept
    {
        m_closed = true;
        m_publishRequestClosed = true;
        m_releaseClosed = true;
    }

    void closeAllAdmission() noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        closeAllAdmissionLocked();
    }

    void signalExternalViolation() noexcept
    {
        bool shouldWake = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_stateViolation) {
                m_stateViolation = true;
                closeAllAdmissionLocked();
                shouldWake = true;
            }
        }
        wakeOutsideLock(shouldWake);
    }

    [[nodiscard]] OutboundLink* startNext() noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_started != nullptr || m_closed || m_stateViolation || m_head == nullptr) {
            return nullptr;
        }
        OutboundLink* const node = m_head;
        m_head = node->next;
        if (m_head) {
            m_head->prev = nullptr;
        } else {
            m_tail = nullptr;
        }
        node->prev = nullptr;
        node->next = nullptr;
        node->state = OutboundState::Started;
        m_started = node;
        --m_linkedCount;
        return node;
    }

    void completeLocked(OutboundLink& link) noexcept
    {
        if (m_started == &link) {
            m_started = nullptr;
        }
        link.state = OutboundState::Idle;
        link.prev = nullptr;
        link.next = nullptr;
    }

    void complete(OutboundLink& link) noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        completeLocked(link);
    }

    [[nodiscard]] bool removeLinkedLocked(OutboundLink& link) noexcept
    {
        if (link.owner != this || link.state != OutboundState::Linked) {
            return false;
        }
        if (link.prev) {
            link.prev->next = link.next;
        } else {
            m_head = link.next;
        }
        if (link.next) {
            link.next->prev = link.prev;
        } else {
            m_tail = link.prev;
        }
        link.prev = nullptr;
        link.next = nullptr;
        link.state = OutboundState::Idle;
        --m_linkedCount;
        return true;
    }

    [[nodiscard]] OutboundLink* unlinkAllLocked() noexcept
    {
        closeAllAdmissionLocked();
        OutboundLink* detachedHead = nullptr;
        OutboundLink* detachedTail = nullptr;
        auto pushDetached = [&](OutboundLink* const node) noexcept {
            node->prev = nullptr;
            node->next = nullptr;
            node->batchNext = nullptr;
            node->state = OutboundState::Idle;
            if (!detachedHead) {
                detachedHead = node;
                detachedTail = node;
            } else {
                detachedTail->batchNext = node;
                detachedTail = node;
            }
        };

        if (m_started) {
            OutboundLink* const s = m_started;
            m_started = nullptr;
            pushDetached(s);
        }
        while (m_head != nullptr) {
            OutboundLink* const cur = m_head;
            m_head = cur->next;
            pushDetached(cur);
        }
        m_tail = nullptr;
        m_linkedCount = 0;
        return detachedHead;
    }

    [[nodiscard]] bool hasStateViolation() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_stateViolation;
    }

    [[nodiscard]] bool isClosedLocked() const noexcept
    {
        return m_closed || m_stateViolation;
    }

    [[nodiscard]] std::size_t linkedCount() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_linkedCount;
    }

    [[nodiscard]] bool hasStarted() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_started != nullptr;
    }

    [[nodiscard]] std::size_t peakOwnedCount() const noexcept
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_ownedPeak;
    }

private:
    [[nodiscard]] bool isBlockedLocked(const OutboundKind kind) const noexcept
    {
        if (m_closed || m_stateViolation) {
            return true;
        }
        switch (kind) {
        case OutboundKind::PeerCreditRequest:
        case OutboundKind::PeerPublish:
        case OutboundKind::PeerTransaction:
        case OutboundKind::PeerClassDemand:
        case OutboundKind::PeerCreateBufferSet:
            return m_publishRequestClosed || m_releaseClosed;
        case OutboundKind::PeerRelease:
        case OutboundKind::PeerReleaseBufferSet:
        case OutboundKind::PeerGoodbye:
            return m_releaseClosed;
        default:
            return false;
        }
    }

    mutable std::mutex m_mutex;
    OutboundLink* m_head = nullptr;
    OutboundLink* m_tail = nullptr;
    OutboundLink* m_started = nullptr;
    std::size_t m_linkedCount = 0;
    std::size_t m_ownedPeak = 0;
    bool m_closed = false;
    bool m_publishRequestClosed = false;
    bool m_releaseClosed = false;
    bool m_stateViolation = false;
    Hooks m_hooks;
};

namespace detail {

inline void putU16LE(char* const out, const std::size_t offset, const std::uint16_t value) noexcept
{
    out[offset + 0U] = static_cast<char>(value & 0xFFU);
    out[offset + 1U] = static_cast<char>((value >> 8U) & 0xFFU);
}

inline void putU32LE(char* const out, const std::size_t offset, const std::uint32_t value) noexcept
{
    out[offset + 0U] = static_cast<char>(value & 0xFFU);
    out[offset + 1U] = static_cast<char>((value >> 8U) & 0xFFU);
    out[offset + 2U] = static_cast<char>((value >> 16U) & 0xFFU);
    out[offset + 3U] = static_cast<char>((value >> 24U) & 0xFFU);
}

inline void putU64LE(char* const out, const std::size_t offset, const std::uint64_t value) noexcept
{
    for (std::size_t i = 0; i < 8U; ++i) {
        out[offset + i] = static_cast<char>((value >> (8U * i)) & 0xFFU);
    }
}

inline void putHeaderLE(char* const out, const std::uint16_t typeValue) noexcept
{
    putU16LE(out, 0U, typeValue);
    putU16LE(out, 2U, 0U);
}

} // namespace detail

inline constexpr std::size_t kMaxControlWireBytes = 80U;

[[nodiscard]] inline std::size_t encodeInstallInline(
    char* const out,
    const std::uint64_t allocationId,
    const std::uint64_t mappedBytes,
    const std::uint64_t payloadOffset,
    const std::uint64_t payloadCapacity,
    const std::uint64_t alignment,
    const std::uint32_t accessCode) noexcept
{
    detail::putHeaderLE(out, 4U);
    detail::putU64LE(out, 4U, allocationId);
    detail::putU64LE(out, 12U, mappedBytes);
    detail::putU64LE(out, 20U, payloadOffset);
    detail::putU64LE(out, 28U, payloadCapacity);
    detail::putU64LE(out, 36U, alignment);
    detail::putU32LE(out, 44U, accessCode);
    return 48U;
}

[[nodiscard]] inline std::size_t encodeGrantInline(
    char* const out,
    const std::uint64_t allocationId,
    const std::uint64_t leaseId,
    const std::uint32_t generation,
    const std::uint64_t classBytes,
    const std::uint64_t alignment,
    const std::uint64_t mappedBytes,
    const std::uint64_t payloadOffset) noexcept
{
    detail::putHeaderLE(out, 5U);
    detail::putU64LE(out, 4U, allocationId);
    detail::putU64LE(out, 12U, leaseId);
    detail::putU32LE(out, 20U, generation);
    detail::putU32LE(out, 24U, 0U);
    detail::putU64LE(out, 28U, classBytes);
    detail::putU64LE(out, 36U, alignment);
    detail::putU64LE(out, 44U, mappedBytes);
    detail::putU64LE(out, 52U, payloadOffset);
    return 60U;
}

[[nodiscard]] inline std::size_t encodeRetireInline(
    char* const out, const std::uint64_t allocationId, const std::uint32_t accessCode) noexcept
{
    detail::putHeaderLE(out, 6U);
    detail::putU64LE(out, 4U, allocationId);
    detail::putU32LE(out, 12U, accessCode);
    return 16U;
}

[[nodiscard]] inline std::size_t encodeCreditRequestInline(
    char* const out, const std::uint64_t requestedBytes, const std::uint64_t alignment) noexcept
{
    detail::putHeaderLE(out, 7U);
    detail::putU64LE(out, 4U, requestedBytes);
    detail::putU64LE(out, 12U, alignment);
    return 20U;
}

[[nodiscard]] inline std::size_t encodeReleaseInline(
    char* const out, const std::uint64_t leaseId, const std::uint32_t generation) noexcept
{
    detail::putHeaderLE(out, 9U);
    detail::putU64LE(out, 4U, leaseId);
    detail::putU32LE(out, 12U, generation);
    detail::putU32LE(out, 16U, 0U);
    return 20U;
}

[[nodiscard]] inline std::size_t encodeGoodbyeInline(char* const out, const std::uint64_t grantsReceived) noexcept
{
    detail::putHeaderLE(out, 10U);
    detail::putU64LE(out, 4U, grantsReceived);
    return 12U;
}

[[nodiscard]] inline std::size_t encodeReclaimInline(
    char* const out,
    const std::uint64_t classBytes,
    const std::uint64_t alignment,
    const std::uint64_t count) noexcept
{
    detail::putHeaderLE(out, 12U);
    detail::putU64LE(out, 4U, classBytes);
    detail::putU64LE(out, 12U, alignment);
    detail::putU64LE(out, 20U, count);
    return 28U;
}

[[nodiscard]] inline std::size_t encodeClassDemandInline(
    char* const out,
    const std::uint64_t bytes,
    const std::uint64_t alignment,
    const std::uint64_t sequence) noexcept
{
    detail::putHeaderLE(out, 14U);
    detail::putU64LE(out, 4U, bytes);
    detail::putU64LE(out, 12U, alignment);
    detail::putU64LE(out, 20U, sequence);
    return 28U;
}

[[nodiscard]] inline std::size_t encodeCreateBufferSetInline(
    char* const out,
    const std::uint64_t requestId,
    const std::uint64_t bytes,
    const std::uint64_t alignment,
    const std::uint32_t bufferCount) noexcept
{
    detail::putHeaderLE(out, 17U);
    detail::putU64LE(out, 4U, requestId);
    detail::putU64LE(out, 12U, bytes);
    detail::putU64LE(out, 20U, alignment);
    detail::putU32LE(out, 28U, bufferCount);
    detail::putU32LE(out, 32U, 0U);
    return 36U;
}

[[nodiscard]] inline std::size_t encodeBufferSetGrantInline(
    char* const out,
    const std::uint64_t setId,
    const std::uint32_t slotIndex,
    const std::uint64_t allocationId,
    const std::uint64_t leaseId,
    const std::uint32_t generation,
    const std::uint64_t mappedBytes,
    const std::uint64_t payloadOffset,
    const std::uint64_t payloadCapacity,
    const std::uint64_t alignment) noexcept
{
    detail::putHeaderLE(out, 19U);
    detail::putU64LE(out, 4U, setId);
    detail::putU32LE(out, 12U, slotIndex);
    detail::putU32LE(out, 16U, 0U);
    detail::putU64LE(out, 20U, allocationId);
    detail::putU64LE(out, 28U, leaseId);
    detail::putU32LE(out, 36U, generation);
    detail::putU32LE(out, 40U, 0U);
    detail::putU64LE(out, 44U, mappedBytes);
    detail::putU64LE(out, 52U, payloadOffset);
    detail::putU64LE(out, 60U, payloadCapacity);
    detail::putU64LE(out, 68U, alignment);
    return 76U;
}

[[nodiscard]] inline std::size_t encodeReleaseBufferSetInline(
    char* const out,
    const std::uint64_t setId) noexcept
{
    detail::putHeaderLE(out, 20U);
    detail::putU64LE(out, 4U, setId);
    return 12U;
}

[[nodiscard]] inline std::size_t encodeClassRetiredInline(
    char* const out,
    const std::uint64_t bytes,
    const std::uint64_t alignment,
    const std::uint64_t revision,
    const bool forgotten) noexcept
{
    detail::putHeaderLE(out, 22U);
    detail::putU64LE(out, 4U, bytes);
    detail::putU64LE(out, 12U, alignment);
    detail::putU64LE(out, 20U, revision);
    out[28U] = forgotten ? 1 : 0;
    return 29U;
}

} // namespace GraphicsFramePlane
