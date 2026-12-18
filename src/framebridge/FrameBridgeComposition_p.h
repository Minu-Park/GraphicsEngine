#pragma once

#include "framebridge/FrameBridge_p.h"

namespace GraphicsFramePlane { class GraphicsFramePlaneHost; }

namespace GraphicsFrameBridge::detail
{
struct Composition
{
    /**
     * Native composition seam, not a consuming API. The pointer's ownership
     * (including an aliasing pointer) must keep Host, Broker, and Engine alive
     * in that order until the last Host, HostSession, or Invitation handle is destroyed.
     * No broker or callbacks are replaced.
     */
    [[nodiscard]] static std::unique_ptr<Host> useExistingHost(
        std::shared_ptr<GraphicsFramePlane::GraphicsFramePlaneHost> existing);
};
} // namespace GraphicsFrameBridge::detail
