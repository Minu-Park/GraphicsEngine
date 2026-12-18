#include "backend/GraphicsEngine.h"
#include "frameplane/GraphicsFramePlaneHost.h"

#include <string>
#include <type_traits>

static_assert(std::is_same_v<GraphicsFramePlane::PlaneText, std::string>);

int main()
{
    GraphicsEngine engine({16U * 1024U * 1024U});
    GraphicsSharedBroker broker(engine);
    const auto host = GraphicsFramePlane::GraphicsFramePlaneHost::create(broker);
    return host && host.value()->sessionCount() == 0 ? 0 : 1;
}
