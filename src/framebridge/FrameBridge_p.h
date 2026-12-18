#pragma once

// Native Producer proof only. This header and target are not installed.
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

struct AcceptedProducer
{
    std::uint64_t peerId;
    std::uint64_t epoch;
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
    /**
     * Pins the newly spawned child before waiting for its handshake.
     * Call immediately after spawn, on its owner thread before reaping it.
     * The invocation consumes the invitation. Host callbacks and shutdown
     * continue to belong to the existing composition.
     */
    [[nodiscard]] std::optional<AcceptedProducer> accept(
        Invitation invitation, std::uint64_t spawnedPid,
        int timeoutMs, std::string* error = nullptr) const;

private:
    friend struct detail::Composition;
    struct Impl;
    explicit Host(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> m_impl;
};

class Producer final
{
public:
    /** A child connects through its invitation; the role cannot change. */
    [[nodiscard]] static std::unique_ptr<Producer> connect(
        const std::string& childToken, std::string* error = nullptr);
    ~Producer();

    /** Explicitly asks again for this exact class after a bounded wait. */
    [[nodiscard]] bool requestCredit(WriterClass writerClass);
    [[nodiscard]] bool waitForCredit(
        WriterClass writerClass, std::chrono::steady_clock::time_point deadline);
    [[nodiscard]] GraphicsResult<GraphicsFrameContext> tryBeginFrame(std::size_t bytes) noexcept;
    /** Enqueues publication; a true return is not a host receipt. */
    [[nodiscard]] bool publish(const GraphicsFrame& frame);

private:
    struct Impl;
    explicit Producer(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> m_impl;
};
} // namespace GraphicsFrameBridge
