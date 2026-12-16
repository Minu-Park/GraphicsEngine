#pragma once

#include "ipc/NativeSharedRegion.h"

#include <QString>

namespace Ipc::native
{
[[nodiscard]] inline QString qtContractMessage(ContractError reason) noexcept
{
    switch (reason) {
#define GE_REGION_CONTRACT_ERROR(reason, message) case ContractError::reason: return QStringLiteral(message);
#include "ipc/RegionContractErrors.inc"
#undef GE_REGION_CONTRACT_ERROR
    case ContractError::None: break;
    }
    return {};
}
}
