#pragma once

// Backend-only binding. No installed Engine declaration depends on the profile.
#ifdef GRAPHICSENGINE_NATIVE_BACKING
#include "ipc/NativeSharedRegion.h"
namespace Ipc { using SharedRegion = NativeSharedRegion; }

namespace graphics_backend_detail {
using RegionError = Ipc::native::Error;
inline void reportRegionError(RegionError* error, const char* message)
{
    if (error) *error = {message};
}
}
#else
#include "ipc/SharedRegion.h"

namespace graphics_backend_detail {
using RegionError = QString;
inline void reportRegionError(RegionError* error, const char* message)
{
    if (error) *error = QString::fromLatin1(message);
}
}
#endif
