#pragma once

/**
 * @file GraphicsOpenAddressedTable.h
 * @brief Backend-private helpers for fixed-capacity linear-probing tables of non-owning entry pointers.
 *
 * The tables hold no allocation of their own: the caller owns a power-of-two array of `Entry*` (null marks an empty
 * slot) and a function that maps an entry to its home index. These helpers never allocate and never throw, so they
 * are safe on `noexcept` and per-frame paths.
 */

#include <cstddef>

namespace graphics_backend_detail {

/**
 * Empties @p holeIndex and shifts later entries of the same probe cluster back so every remaining entry stays
 * reachable from its home index by linear probing.
 *
 * An entry may fill the hole only when the hole lies on its probe path, that is between its home index and its
 * current index. An entry that sits at its own home index, or whose path does not cross the hole, stays where it is,
 * but the scan has to continue past it: a later entry of the same cluster can still have been displaced across the
 * hole, and stopping at the first entry that cannot move would strand it behind a now-empty slot.
 *
 * @param table power-of-two array of entry pointers; the slot at @p holeIndex is overwritten
 * @param capacity number of slots in @p table (a power of two)
 * @param holeIndex index of the slot being erased
 * @param homeIndex callable `std::size_t(const Entry&) noexcept` returning an entry's home index in `[0, capacity)`
 */
template <typename Entry, typename HomeIndexFn>
void eraseOpenAddressedSlot(
    Entry** const table, const std::size_t capacity, const std::size_t holeIndex, HomeIndexFn&& homeIndex) noexcept
{
    const std::size_t mask = capacity - 1U;
    std::size_t hole = holeIndex;
    std::size_t probe = holeIndex;
    for (std::size_t scanned = 1U; scanned < capacity; ++scanned)
    {
        probe = (probe + 1U) & mask;
        Entry* const candidate = table[probe];
        if (candidate == nullptr) break;
        const std::size_t home = homeIndex(*candidate);
        if (((hole - home) & mask) < ((probe - home) & mask))
        {
            table[hole] = candidate;
            hole = probe;
        }
    }
    table[hole] = nullptr;
}

} // namespace graphics_backend_detail
