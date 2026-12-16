#pragma once

// Backend-only binding. No installed Engine declaration depends on the profile.
#ifdef GRAPHICSENGINE_NATIVE_BACKING
#include "ipc/NativeSharedRegion.h"
namespace Ipc { using SharedRegion = NativeSharedRegion; }

namespace graphics_backend_detail {
using RegionError = Ipc::native::Error;
inline void reportRegionError(RegionError* error, Ipc::native::ContractError reason)
{
    if (error) *error = {reason};
}
}
#else
#include "ipc/SharedRegion.h"
#include "ipc/QtRegionContractError.h"

namespace graphics_backend_detail {
using RegionError = QString;
inline void reportRegionError(RegionError* error, Ipc::native::ContractError reason)
{
    if (error) *error = Ipc::native::qtContractMessage(reason);
}
}
#endif
