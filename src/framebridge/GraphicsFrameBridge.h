#pragma once

#include "GraphicsEngineFrameBridgeExport.h"
#include "engine/GraphicsFrameInternals.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

class GraphicsFrame;

namespace GraphicsFrameBridge
{
namespace detail { struct Composition; }

struct WriterClass
{
    std::size_t bytes;
    std::size_t alignment;
    std::size_t slots; // Used to invite writers; a peer credit request uses only bytes and alignment.
};

struct Launch
{
    std::string childToken;
    // In a fork/exec launcher, run this in the child before exec, if present.
    std::function<void()> childSetup;
};

enum class Role : std::uint8_t { Producer, OfferedReader, ReadWrite };

struct ByteView
{
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

struct FrameView
{
    const GraphicsFrame* frames;
    std::size_t count;
    ByteView correlation;
};

enum class OfferStatus : std::uint8_t
{
    Enqueued,
    NotReader,
    Ended,
    NeedsMaterialization,
    Rejected,
};

struct OfferResult
{
    OfferStatus status;
    std::uint64_t id;
};

/**
 * Hold through peer exit. An accepted writer session retains its original
 * producer registration even if the registration handle is dropped.
 */
class GRAPHICSENGINEFRAMEBRIDGE_EXPORT HostSession final
{
public:
    ~HostSession();
    [[nodiscard]] std::uint64_t peerId() const noexcept;
    [[nodiscard]] std::uint64_t epoch() const noexcept;
    [[nodiscard]] std::size_t liveOffers() const noexcept;

    /** Enqueue a targeted offer of an existing broker-visible frame. Does not copy or imply receipt. */
    [[nodiscard]] OfferResult offer(const GraphicsFrame& frame, ByteView correlation = {});

private:
    friend class Host;
    struct Impl;
    explicit HostSession(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> m_impl;
};

class GRAPHICSENGINEFRAMEBRIDGE_EXPORT Invitation final
{
public:
    ~Invitation();
    Invitation(Invitation&&) noexcept;
    Invitation& operator=(Invitation&&) noexcept;

    /** Prepare once, on the spawning thread. Keep the invitation until accept. */
    [[nodiscard]] std::optional<Launch> prepareChild(std::string* error = nullptr);

private:
    friend class Host;
    struct Impl;
    explicit Invitation(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> m_impl;
};

struct SessionEvent
{
    enum class Kind : std::uint8_t { Ended, EpochDead };
    std::uint64_t peerId;
    std::uint64_t epoch;
    Kind kind;
    bool cleanGoodbye;
};

struct HostCallbacks
{
    // Callbacks run on the native session thread and must not throw, shut down the host,
    // or destroy the owner there. Copy a frame to retain it; the view is borrowed.
    std::function<void(std::uint64_t peerId, std::uint64_t epoch, FrameView)> onPublication;
    std::function<void(std::uint64_t peerId, std::uint64_t epoch, std::uint64_t offer)> onOfferReleased;
    std::function<void(SessionEvent)> onSessionEvent;
};

/** A producer registration belongs to exactly one standalone Host. */
class GRAPHICSENGINEFRAMEBRIDGE_EXPORT ProducerHandle final
{
public:
    ~ProducerHandle();
    ProducerHandle(ProducerHandle&&) noexcept;
    ProducerHandle& operator=(ProducerHandle&&) noexcept;

private:
    friend class Host;
    friend struct detail::Composition;
    struct Impl;
    explicit ProducerHandle(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> m_impl;
};

class GRAPHICSENGINEFRAMEBRIDGE_EXPORT Host final
{
public:
    /** Creates and owns one native Engine, Broker and FramePlane host with a positive fixed payload budget. */
    [[nodiscard]] static std::unique_ptr<Host> createStandalone(
        std::size_t budgetBytes, HostCallbacks callbacks = {}, std::string* error = nullptr);
    ~Host();

    /** Stops the standalone host and joins its callbacks. Stop and reap your peers first. */
    void shutdown() noexcept;
    [[nodiscard]] std::unique_ptr<ProducerHandle> registerProducer(
        std::string name, std::size_t budgetBytes, std::string* error = nullptr);

    [[nodiscard]] std::optional<Invitation> inviteProducer(
        std::uint64_t peerId, const ProducerHandle& producer, WriterClass writerClass,
        std::string* error = nullptr) const;
    [[nodiscard]] std::optional<Invitation> inviteOfferedReader(
        std::uint64_t peerId, std::string* error = nullptr) const;
    [[nodiscard]] std::optional<Invitation> inviteReadWrite(
        std::uint64_t peerId, const ProducerHandle& producer, WriterClass writerClass,
        std::string* error = nullptr) const;
    /**
     * Pins the newly spawned child before waiting for its handshake.
     * Call immediately after spawn, on its owner thread before reaping it.
     * The invocation consumes the invitation. Host callbacks and shutdown
     * continue to belong to the existing composition.
     */
    [[nodiscard]] std::unique_ptr<HostSession> accept(
        Invitation invitation, std::uint64_t spawnedPid,
        int timeoutMs, std::string* error = nullptr) const;

private:
    friend struct detail::Composition;
    struct Impl;
    explicit Host(std::unique_ptr<Impl> impl) noexcept;
    [[nodiscard]] std::optional<Invitation> inviteWriter(
        Role role, std::uint64_t peerId, const ProducerHandle& producer,
        WriterClass writerClass, std::string* error) const;
    std::unique_ptr<Impl> m_impl;
};

/** Enqueue outcomes from the existing FramePlane publication path, not consumer acknowledgment. */
enum class PublishStatus : std::uint8_t
{
    Enqueued,
    NotProducer,
    Closed,
    NoGrantedStorage,
    EncodeFailed,
    SendFailed,
    InvalidCorrelation,
    CorrelationTooLarge,
    InvalidBatch,
    NotShareable,
    ReferenceNotAuthorized,
    OutboxFull,
    Aborted,
    SealedNotSent,
};

struct PeerCallbacks
{
    // Both callbacks run on the IPC thread and must not throw. Copy a frame to retain it; do not keep the view or route pointer.
    // Do not destroy the Peer inside a callback. Callback state must outlive the Peer.
    std::function<void(FrameView)> onOffer;
    std::function<void()> onEnded;
};

class GRAPHICSENGINEFRAMEBRIDGE_EXPORT Peer final
{
public:
    /** A child connects through its invitation; the role cannot change. */
    [[nodiscard]] static std::unique_ptr<Peer> connect(
        const std::string& childToken, Role role, PeerCallbacks callbacks = {}, std::string* error = nullptr);
    ~Peer();

    /** Explicitly asks again for this exact class after a bounded wait. */
    [[nodiscard]] bool requestCredit(WriterClass writerClass);
    [[nodiscard]] bool waitForCredit(
        WriterClass writerClass, std::chrono::steady_clock::time_point deadline);
    [[nodiscard]] GraphicsResult<GraphicsFrameContext> tryBeginFrame(std::size_t bytes) noexcept;
    /** Enqueues publication; a true return is not a host receipt. */
    [[nodiscard]] bool publish(const GraphicsFrame& frame);
    /** Uses the writer-only publication path with optional opaque correlation bytes. */
    [[nodiscard]] PublishStatus publishRouted(const GraphicsFrame& frame, ByteView correlation);
    /**
     * Enqueues one atomic batch in input order: new writer frames, live authorized offered frames, and/or
     * writer frames this peer already published and still holds. Borrowed arguments are read during this call.
     * A reference-only batch consumes no writer credit. Pre-seal refusal leaves the batch untouched;
     * SealedNotSent means sealed writer frames must be dropped for normal release, not re-submitted.
     */
    [[nodiscard]] PublishStatus publishTransaction(
        const GraphicsFrame* const* frames, std::size_t count, ByteView correlation = {});
    [[nodiscard]] std::size_t availableCredits() const;
    /** Checks an existing offered span without mapping, copying or extending its lifetime. */
    [[nodiscard]] bool mayBorrow(const GraphicsAllocationRef& allocation, const void* data, std::size_t bytes) const noexcept;
    /** Asynchronous graceful end. Drop held frames first and wait for onEnded before destruction. */
    void goodbye() noexcept;

private:
    struct Impl;
    explicit Peer(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> m_impl;
};
} // namespace GraphicsFrameBridge
