#pragma once
#include <cstddef>
#include <cstdint>
#ifdef GRAPHICSENGINE_FRAMEPLANE_TEST_PROBES
namespace GraphicsFramePlaneTestProbe {
enum class Path { Retire, Release, FinalRelease, Freed, Duplicate, Views, Roster, ReaderSlot };
void begin(Path) noexcept;
void end(Path) noexcept;
void waitPeerPumpGate() noexcept;
void waitFreedObserverGate() noexcept;
void recordRetireQueueDelta(std::ptrdiff_t delta) noexcept;
void resetRetireQueueCount() noexcept;
std::size_t retireQueueCount() noexcept;
void recordCreditRequest(std::uint64_t bytes, std::uint64_t alignment) noexcept;
struct Scope { explicit Scope(Path p) noexcept : path(p) { begin(p); } ~Scope() { end(path); } Path path; };
}
#define FRAMEPLANE_TEST_PROBE(path) GraphicsFramePlaneTestProbe::Scope framePlaneTestScope(GraphicsFramePlaneTestProbe::Path::path)
#else
#define FRAMEPLANE_TEST_PROBE(path) ((void)0)
#endif
