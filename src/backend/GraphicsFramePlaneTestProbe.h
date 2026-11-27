#pragma once
#include <cstddef>
#include <cstdint>
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
namespace GraphicsFramePlaneTestProbe {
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
void begin(Path) noexcept;
void end(Path) noexcept;
void waitPeerPumpGate() noexcept;
void waitFreedObserverGate(std::uint64_t peerId) noexcept;
void observeHostWrite(std::uint64_t peerId, bool frame, bool prepared, std::size_t sent, std::size_t total) noexcept;
void recordCreditRequest(std::uint64_t bytes, std::uint64_t alignment) noexcept;
struct Scope { explicit Scope(Path p) noexcept : path(p) { begin(p); } ~Scope() { end(path); } Path path; };
}
#define FRAMEPLANE_TEST_PROBE(path) GraphicsFramePlaneTestProbe::Scope framePlaneTestScope(GraphicsFramePlaneTestProbe::Path::path)
#else
#define FRAMEPLANE_TEST_PROBE(path) ((void)0)
#endif
