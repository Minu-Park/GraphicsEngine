#pragma once

// Private native source-build facade. This header and target are not installed.
#include "engine/GraphicsFrameContext.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

class GraphicsFrame;
class GraphicsProducer;

namespace GraphicsFrameBridge
{
namespace detail { struct Composition; }

struct WriterClass
{
    std::size_t bytes;
    std::size_t alignment;
    std::size_t slots;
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

struct OfferView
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

class HostSession final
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

class Invitation final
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

/** Refers to the composition's existing host. Does not create a credit authority. */
class Host final
{
public:
    ~Host();

    [[nodiscard]] std::optional<Invitation> inviteProducer(
        std::uint64_t peerId, std::shared_ptr<const GraphicsProducer> producer,
        WriterClass writerClass, std::string* error = nullptr) const;
    [[nodiscard]] std::optional<Invitation> inviteOfferedReader(
        std::uint64_t peerId, std::string* error = nullptr) const;
    [[nodiscard]] std::optional<Invitation> inviteReadWrite(
        std::uint64_t peerId, std::shared_ptr<const GraphicsProducer> producer,
        WriterClass writerClass, std::string* error = nullptr) const;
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
        Role role, std::uint64_t peerId, std::shared_ptr<const GraphicsProducer> producer,
        WriterClass writerClass, std::string* error) const;
    std::unique_ptr<Impl> m_impl;
};

struct PeerCallbacks
{
    // Both callbacks run on the IPC thread. Copy a frame to retain it; do not keep the view or route pointer.
    // Do not destroy the Peer inside a callback. Callback state must outlive the Peer.
    std::function<void(OfferView)> onOffer;
    std::function<void()> onEnded;
};

class Peer final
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
