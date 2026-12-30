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
/** Holds the threads that reach one point while it is closed; entered tells that one has. */
struct Gate final
{
    std::atomic<bool> closed{false};
    std::atomic<bool> entered{false};
    void close() noexcept { entered.store(false); closed.store(true); }
    void open() noexcept { closed.store(false); }
    void wait() noexcept
    {
        if (!closed.load()) return;
        entered.store(true);
        while (closed.load()) std::this_thread::yield();
    }
};
/** createBufferSet() has queued its request and has not begun to wait for the reply. */
inline Gate bufferSetRequested;
/** The release of a buffer set holds the buffer set lock and takes the lease index lock next. */
inline Gate bufferSetReleasing;
/** The ended Peer session is about to take its locks and drop every queued record. */
inline Gate peerReap;
/** Before the selected Host's next pump, after it has selected its outbound link. */
inline Gate hostBeforePump;
inline std::atomic<std::uint64_t> hostBeforePumpPeer{0};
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
// Pass-counted staging gate at the top of a credit wait's loop, before it refreshes the demand it relies on.
// A negative count disarms the gate; each positive count lets one pass continue, and at zero the calling wait
// spins until disarmed. Tests arm exactly the passes that precede the iteration they want to freeze, so the
// freeze is deterministic without holding the wait lock (the caller drops it around this gate).
inline std::atomic<int> creditWaitRefreshPasses{-1};
inline std::atomic<bool> creditWaitRefreshEntered{false};
inline void waitCreditWaitRefreshGate() noexcept
{
    const int passes = creditWaitRefreshPasses.load();
    if (passes < 0) return;
    if (passes > 0) {
        creditWaitRefreshPasses.fetch_sub(1);
        return;
    }
    creditWaitRefreshEntered.store(true);
    while (creditWaitRefreshPasses.load() == 0) std::this_thread::yield();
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
    HostCommit,
    /** Host: the next top-up grant attempt fails after a class-control operation already applied its target. */
    HostTopUp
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
