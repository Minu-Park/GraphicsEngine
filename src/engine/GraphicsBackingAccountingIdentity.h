#pragma once

// Private, source-build-only capability shared by allocation providers and
// presentation accounting. Deliberately not an installed frame contract or
// a reference/lease authority. Consumers require no link to a provider.
#include <cstddef>
#include <cstdint>
#include <tuple>

namespace graphics::storage
{
struct BrokerBackingIdentity
{
    std::uint64_t domain = 0;
    std::uint64_t issuer = 0;
    std::uint64_t allocation = 0;
    std::uint32_t generation = 0;
    // Whole backing layout, not a frame span's offset and extent. Equal
    // proven identities have equal layouts; incompatible witnesses do not merge.
    std::size_t mappedBytes = 0;
    std::size_t payloadOffset = 0;
    std::size_t payloadCapacity = 0;
    std::size_t alignment = 0;

    [[nodiscard]] auto fields() const noexcept
    {
        return std::tie(domain, issuer, allocation, generation,
                        mappedBytes, payloadOffset, payloadCapacity, alignment);
    }
    friend bool operator==(const BrokerBackingIdentity& a, const BrokerBackingIdentity& b) noexcept
    {
        return a.fields() == b.fields();
    }
    friend bool operator<(const BrokerBackingIdentity& a, const BrokerBackingIdentity& b) noexcept
    {
        return a.fields() < b.fields();
    }
};

class BackingAccountingIdentityProvider
{
public:
    virtual ~BackingAccountingIdentityProvider() = default;
    /** Immutable identity only, while the caller retains the allocation. Must not lock, allocate or grant rights. */
    [[nodiscard]] virtual bool brokerBackingIdentity(BrokerBackingIdentity&) const noexcept = 0;
};
}
