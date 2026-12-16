#include "ipc/SharedRegion.h"
#include "ipc/QtRegionContractError.h"

#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

namespace Ipc
{
namespace
{
static_assert(std::numeric_limits<qsizetype>::digits == std::numeric_limits<std::ptrdiff_t>::digits);
static_assert(std::is_same_v<quint64, RegionDescriptor::ByteCount>);

void describe(QString* error, const native::Error& detail)
{
    if (!error) return;
    if (detail.reason != native::ContractError::None) {
        *error = native::qtContractMessage(detail.reason);
        return;
    }
    const auto operation = QString::fromLatin1(detail.operation);
#ifdef _WIN32
    *error = QStringLiteral("%1 failed (%2).").arg(operation).arg(detail.code);
#else
    *error = QStringLiteral("%1 failed: %2.").arg(operation,
        QString::fromLocal8Bit(std::strerror(static_cast<int>(detail.code))));
#endif
}
}

std::shared_ptr<SharedRegion> SharedRegion::create(qsizetype sizeBytes, QString* error)
{
    return createInternal(sizeBytes, nullptr, error);
}

std::shared_ptr<SharedRegion> SharedRegion::createCommitted(
    qsizetype sizeBytes, CreateFailure& failure, QString* error)
{
    failure = CreateFailure::Platform;
    return createInternal(sizeBytes, &failure, error);
}

std::shared_ptr<SharedRegion> SharedRegion::createInternal(
    qsizetype sizeBytes, CreateFailure* commitment, QString* error)
{
    native::Error detail;
    if (!native::validateCreate(sizeBytes, commitment != nullptr, &detail)) {
        describe(error, detail);
        return {};
    }
    auto region = std::shared_ptr<SharedRegion>(new SharedRegion());
    native::CreateFailure failure = native::CreateFailure::Platform;
    region->_data = native::create(sizeBytes, commitment ? &failure : nullptr,
                                   region->_descriptor, region->_readOnlyDescriptor, &detail);
    if (!region->_data) {
        if (commitment) {
            switch (failure) {
            case native::CreateFailure::Capacity: *commitment = CreateFailure::Capacity; break;
            case native::CreateFailure::BackingStoreCapacity: *commitment = CreateFailure::BackingStoreCapacity; break;
            case native::CreateFailure::Platform: *commitment = CreateFailure::Platform; break;
            }
        }
        describe(error, detail);
        return {};
    }
    region->_size = sizeBytes;
    region->_writable = true;
    return region;
}

std::shared_ptr<SharedRegion> SharedRegion::open(RegionDescriptor descriptor, qsizetype sizeBytes,
                                                 bool writable, QString* error)
{
    return openInternal(std::move(descriptor), sizeBytes, writable, false, error);
}

std::shared_ptr<SharedRegion> SharedRegion::openReadOnly(RegionDescriptor descriptor, qsizetype sizeBytes,
                                                         QString* error)
{
    return openInternal(std::move(descriptor), sizeBytes, false, true, error);
}

std::shared_ptr<SharedRegion> SharedRegion::openInternal(RegionDescriptor descriptor, qsizetype sizeBytes,
                                                         bool writable, bool requireReadOnlyDescriptor,
                                                         QString* error)
{
    native::Error detail;
    if (!native::validateOpen(descriptor, sizeBytes, &detail)) {
        describe(error, detail);
        return {};
    }
    auto region = std::shared_ptr<SharedRegion>(new SharedRegion());
    region->_data = native::open(std::move(descriptor), sizeBytes, writable, requireReadOnlyDescriptor,
                                 region->_readOnlyDescriptor, &detail);
    if (!region->_data) {
        describe(error, detail);
        return {};
    }
    region->_size = sizeBytes;
    region->_writable = writable;
    return region;
}

RegionDescriptor SharedRegion::exportReadOnlyDescriptor(QString* error) const
{
    native::Error detail;
    auto result = native::duplicate(_readOnlyDescriptor, _size, false, &detail);
    if (!result.valid()) describe(error, detail);
    return result;
}

RegionDescriptor SharedRegion::exportWritableDescriptor(QString* error) const
{
    native::Error detail;
    auto result = native::duplicate(_descriptor, _size, true, &detail);
    if (!result.valid()) describe(error, detail);
    return result;
}

std::shared_ptr<SharedRegion> SharedRegion::mapReadOnly(QString* error) const
{
    auto descriptor = exportReadOnlyDescriptor(error);
    if (!descriptor.valid()) return {};
    return openReadOnly(std::move(descriptor), _size, error);
}

SharedRegion::~SharedRegion()
{
    native::unmap(_data, _size);
}
}
