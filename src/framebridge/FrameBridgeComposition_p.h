#pragma once

#include "framebridge/GraphicsFrameBridge.h"

class GraphicsProducer;

namespace GraphicsFramePlane { class GraphicsFramePlaneHost; }

namespace GraphicsFrameBridge::detail
{
struct GRAPHICSENGINEFRAMEBRIDGE_EXPORT Composition
{
    /**
     * Native composition seam, not a consuming API. The pointer's ownership
     * (including an aliasing pointer) must keep Host, Broker, and Engine alive
     * in that order until the last Host, HostSession, or Invitation handle is destroyed.
     * No broker or callbacks are replaced.
     */
    [[nodiscard]] static std::unique_ptr<Host> useExistingHost(
        std::shared_ptr<GraphicsFramePlane::GraphicsFramePlaneHost> existing);
    /** Internal only: bind a producer already registered by that composition, not by the facade. */
    [[nodiscard]] static std::unique_ptr<ProducerHandle> bindProducer(
        const Host& host, std::shared_ptr<const GraphicsProducer> producer);
};
} // namespace GraphicsFrameBridge::detail
