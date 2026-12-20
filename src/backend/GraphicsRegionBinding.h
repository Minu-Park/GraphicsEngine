#pragma once

// Backend-only binding. No installed Engine declaration depends on the profile.
#include "ipc/NativeSharedRegion.h"
namespace Ipc { using SharedRegion = NativeSharedRegion; }

namespace graphics_backend_detail {
using RegionError = Ipc::native::Error;
inline void reportRegionError(RegionError* error, Ipc::native::ContractError reason)
{
    if (error) *error = {reason};
}
}
