#pragma once

#include "ipc/RegionDescriptor.h"

#include <cerrno>
#include <cstddef>
#include <memory>

// Private native operations. Neither the Qt adapter nor the standalone engine
// transfers ownership to a second region object or keeps a second descriptor set.
namespace Ipc::native
{
enum class CreateFailure { Platform, Capacity, BackingStoreCapacity };

// Only classify failures of commitment primitives, not arbitrary mapping
// or descriptor errors. Keep this pure so capacity faults need no OS exhaustion.
[[nodiscard]] constexpr CreateFailure classifyCommitmentError(unsigned long code) noexcept
{
#if defined(_WIN32)
    if (code == ERROR_COMMITMENT_LIMIT || code == ERROR_NOT_ENOUGH_MEMORY || code == ERROR_OUTOFMEMORY)
        return CreateFailure::Capacity;
#elif defined(__linux__)
    if (code == ENOSPC || code == EDQUOT) return CreateFailure::BackingStoreCapacity;
    if (code == ENOMEM) return CreateFailure::Capacity;
#else
    (void)code;
#endif
    return CreateFailure::Platform;
}

enum class ContractError
{
    None,
#define GE_REGION_CONTRACT_ERROR(reason, message) reason,
#include "ipc/RegionContractErrors.inc"
#undef GE_REGION_CONTRACT_ERROR
};

struct Error final
{
    // Contract refusal, or an OS error when the native operation was attempted.
    ContractError reason = ContractError::None;
    const char* operation = nullptr;
    unsigned long code = 0;
};

// Reject malformed requests before allocating the owning shared_ptr. Both
// bindings must validate first; create/open below accept validated inputs.
[[nodiscard]] bool validateCreate(std::ptrdiff_t sizeBytes, bool committed, Error* error);
[[nodiscard]] bool validateOpen(const RegionDescriptor& descriptor, std::ptrdiff_t sizeBytes, Error* error);

// Only used during construction; descriptors remain in the owner's RAII fields
// throughout, including on partial failure. No field is borrowed past the call.
[[nodiscard]] void* create(std::ptrdiff_t sizeBytes, CreateFailure* commitment,
                            RegionDescriptor& writer, RegionDescriptor& reader, Error* error);
[[nodiscard]] void* open(RegionDescriptor descriptor, std::ptrdiff_t sizeBytes, bool writable,
                         bool requireReadOnly, RegionDescriptor& reader, Error* error);
void unmap(void* data, std::ptrdiff_t sizeBytes) noexcept;
[[nodiscard]] RegionDescriptor duplicate(const RegionDescriptor& source, std::ptrdiff_t sizeBytes,
                                         bool writable, Error* error);
}

#ifdef GRAPHICSENGINE_NATIVE_BACKING
namespace Ipc
{
// Backend-private binding for standalone builds. Never installed or linked
// alongside the Qt LocalIpc adapter.
class GRAPHICSENGINEBACKEND_EXPORT NativeSharedRegion final
{
public:
    using CreateFailure = native::CreateFailure;

    static std::shared_ptr<NativeSharedRegion> create(std::ptrdiff_t sizeBytes, native::Error* error = nullptr);
    static std::shared_ptr<NativeSharedRegion> createCommitted(
        std::ptrdiff_t sizeBytes, CreateFailure& failure, native::Error* error = nullptr);
    static std::shared_ptr<NativeSharedRegion> open(
        RegionDescriptor descriptor, std::ptrdiff_t sizeBytes, bool writable, native::Error* error = nullptr);
    static std::shared_ptr<NativeSharedRegion> openReadOnly(
        RegionDescriptor descriptor, std::ptrdiff_t sizeBytes, native::Error* error = nullptr);

    ~NativeSharedRegion();
    NativeSharedRegion(const NativeSharedRegion&) = delete;
    NativeSharedRegion& operator=(const NativeSharedRegion&) = delete;

    [[nodiscard]] std::shared_ptr<NativeSharedRegion> mapReadOnly(native::Error* error = nullptr) const;
    [[nodiscard]] RegionDescriptor exportReadOnlyDescriptor(native::Error* error = nullptr) const;
    [[nodiscard]] RegionDescriptor exportWritableDescriptor(native::Error* error = nullptr) const;
    [[nodiscard]] bool isWritable() const { return _writable; }
    [[nodiscard]] void* data() const { return _writable ? _data : nullptr; }
    [[nodiscard]] const void* constData() const { return _data; }
    [[nodiscard]] std::ptrdiff_t size() const { return _size; }
    [[nodiscard]] const RegionDescriptor& descriptor() const { return _descriptor; }
    [[nodiscard]] const RegionDescriptor& readOnlyDescriptor() const { return _readOnlyDescriptor; }

private:
    NativeSharedRegion() = default;
    static std::shared_ptr<NativeSharedRegion> createInternal(
        std::ptrdiff_t sizeBytes, CreateFailure* commitment, native::Error* error);
    static std::shared_ptr<NativeSharedRegion> openInternal(
        RegionDescriptor descriptor, std::ptrdiff_t sizeBytes, bool writable, bool readOnly, native::Error* error);

    RegionDescriptor _descriptor;
    RegionDescriptor _readOnlyDescriptor;
    std::ptrdiff_t _size = 0;
    void* _data = nullptr;
    bool _writable = false;
};
}
#endif
