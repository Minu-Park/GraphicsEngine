#pragma once
#include <cstddef>
#include <cstdint>
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
#include <atomic>
#include <thread>
namespace GraphicsFramePlaneTestProbe {
inline std::atomic<int> shrinkIdleMilliseconds{30000};
inline std::atomic<std::size_t> retryProbeBytes{0};
inline std::atomic<unsigned> retryAttemptCount{0};
inline std::atomic<std::int64_t> retryAttemptNs[8]{};
inline std::atomic<bool> demandScanGate{false};
inline std::atomic<bool> demandScanEntered{false};
inline void waitDemandScanGate() noexcept
{
    if (!demandScanGate.load()) return;
    demandScanEntered.store(true);
    while (demandScanGate.load()) std::this_thread::yield();
}
inline std::atomic<bool> coldDemandGate{false};
inline std::atomic<bool> coldDemandEntered{false};
inline void waitColdDemandGate() noexcept
{
    if (!coldDemandGate.load()) return;
    coldDemandEntered.store(true);
    while (coldDemandGate.load()) std::this_thread::yield();
}
inline std::atomic<bool> retryRegistrationGate{false};
inline std::atomic<bool> retryRegistrationEntered{false};
inline std::atomic<unsigned> retryRevisionRechecks{0};
inline std::atomic<std::size_t> grantPoolHighWater{0};
// New backings the Host allocated between two of its pumps, counted at the grant and closed at each pump, independent
// of the Host's own per-turn counter: newBackingTurns counts the turns that allocated, maxNewBackingsPerTurn the most any
// one turn allocated.
inline std::atomic<unsigned> newBackingsSincePump{0};
inline std::atomic<unsigned> newBackingTurns{0};
inline std::atomic<unsigned> maxNewBackingsPerTurn{0};
inline void noteNewBacking() noexcept { newBackingsSincePump.fetch_add(1U); }
inline void observePumpBoundary() noexcept
{
    const unsigned turn = newBackingsSincePump.exchange(0U);
    if (turn == 0U) return;
    newBackingTurns.fetch_add(1U);
    unsigned maximum = maxNewBackingsPerTurn.load();
    while (maximum < turn && !maxNewBackingsPerTurn.compare_exchange_weak(maximum, turn)) {}
}
inline void resetNewBackingTurns() noexcept
{
    newBackingsSincePump.store(0U);
    newBackingTurns.store(0U);
    maxNewBackingsPerTurn.store(0U);
}
enum class Path {
    Retire,
    Release,
    FinalRelease,
    Freed,
    Duplicate,
    Views,
    Roster,
    ReaderSlot,
    TopUpGrant,
    HostRelease,
    PeerPublish,
    HostPublishDecode,
    LocalReaderView,
    FrameSourceBegin
};

/**
 * Deterministic failure points of a publication transaction. A test arms one; the code at that point then behaves as if the
 * step had failed. The Peer points leave the sender able to observe a typed result; the Host points end the session as
 * an uncertain disconnect. No point ever lets a partial transaction reach a Host callback.
 */
enum class Fault {
    /** Peer: after classification and encoding, before any writer credit is sealed. */
    PeerBeforeSeal,
    /** Peer: the atomic seal of the writer credits is refused (nothing is consumed). */
    PeerSeal,
    /** Peer: the outbox refuses the committed record after the credits were sealed. */
    PeerEnqueue,
    /** Host: a Publish was received. */
    HostReceive,
    /** Host: the structural decode of the frame bodies. */
    HostDecode,
    /** Host: securing a local reference to one referenced backing. */
    HostRetain,
    /** Host: the commit point, just before the transaction would become visible to the product callback. */
    HostCommit
};
bool injectFault(Fault) noexcept;
void begin(Path) noexcept;
void end(Path) noexcept;
void waitPeerPumpGate() noexcept;
void waitFreedObserverGate(std::uint64_t peerId) noexcept;
void observeHostWrite(std::uint64_t peerId, bool frame, bool prepared, std::size_t sent, std::size_t total) noexcept;
void recordCreditRequest(std::uint64_t bytes, std::uint64_t alignment) noexcept;
struct Scope { explicit Scope(Path p) noexcept : path(p) { begin(p); } ~Scope() { end(path); } Path path; };
}
#define FRAMEPLANE_TEST_PROBE(path) GraphicsFramePlaneTestProbe::Scope framePlaneTestScope(GraphicsFramePlaneTestProbe::Path::path)
#define FRAMEPLANE_TEST_FAULT(point) GraphicsFramePlaneTestProbe::injectFault(GraphicsFramePlaneTestProbe::Fault::point)
#else
#define FRAMEPLANE_TEST_PROBE(path) ((void)0)
#define FRAMEPLANE_TEST_FAULT(point) false
#endif
